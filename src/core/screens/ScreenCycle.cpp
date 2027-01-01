/*
    cheali-charger - open source firmware for a variety of LiPo chargers
    Copyright (C) 2013  Pawel Stawicki. All right reserved.

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/
#include "memory.h"
#include "Screen.h"
#include "LcdPrint.h"
#include "ProgramData.h"
#include "TheveninMethod.h"
#include "Settings.h"
#include "Hardware.h"
#include "Program.h"
#include "DelayStrategy.h"
#include "Version.h"
#include "ProgramDCcycle.h"
#include "Monitor.h"
#include "PolarityCheck.h"
#include "ScreenCycle.h"
#include "Time.h"

//TODO: remove constant: 10 (move to #define)
//time (in seconds) each cycle result screen is displayed
#define CYCLES_SCREEN_PERIOD_SEC    3

namespace Screen { namespace Cycle {

    //TODO_NJ for cyclehistory
    uint16_t cyclesHistoryCapacity[10];
    uint32_t cyclesHistoryTime[10];

    //manual (button) control of the cycle result screens
    static bool manual_;
    static uint8_t manualScreen_;

} // namespace Screen
} // namespace Cycle

void Screen::Cycle::displayCycles()
{
    uint8_t all_scr = ProgramDCcycle::currentCycle/2 + 1;
    uint8_t autoC = (Time::getSeconds() / CYCLES_SCREEN_PERIOD_SEC) % all_scr;

    if(Screen::keyboardButton == BUTTON_START) {
        //back to automatic (time based) switching
        Screen::keyboardButton = BUTTON_NONE;
        manual_ = false;
    } else if(Screen::keyboardButton == BUTTON_INC) {
        //manual control: stop automatic switching, show next result
        if(!manual_) {
            manual_ = true;
            manualScreen_ = autoC;
        }
        if(manualScreen_ + 1 < all_scr)
            manualScreen_++;
        Screen::keyboardButton = BUTTON_NONE;
    } else if(Screen::keyboardButton == BUTTON_DEC) {
        if(manual_) {
            if(manualScreen_ > 0) {
                manualScreen_--;
                Screen::keyboardButton = BUTTON_NONE;
            }
        }
    } else if(manual_ && manualScreen_ >= all_scr) {
        manualScreen_ = all_scr - 1;
    }

    uint8_t c = manual_ ? manualScreen_ : autoC;
    lcdSetCursor0_0();
    lcdPrintUnsigned(c+1, 1);
    lcdPrintChar(SCREEN_EMPTY_CELL_CHAR);
    lcdPrintTime(cyclesHistoryTime[c*2], 6);
    lcdPrintSpace1();
    lcdPrintChar(SCREEN_FULL_CELL_CHAR);
    lcdPrintTime(cyclesHistoryTime[c*2+1], 6);
    lcdPrintSpaces();

    lcdSetCursor0_1();
    lcdPrintCharge(cyclesHistoryCapacity[c*2],8);
    lcdPrintCharge(cyclesHistoryCapacity[c*2+1],8);
    lcdPrintSpaces();
}

void Screen::Cycle::resetCycleHistory()
{
    manual_ = false;
    manualScreen_ = 0;
    for (uint8_t i = 0; i < 10; i++) {
        cyclesHistoryTime[i] = 0;
        cyclesHistoryCapacity[i] = 0;
    }
}

void Screen::Cycle::storeCycleHistoryInfo()
{
    uint8_t c = ProgramDCcycle::currentCycle;
    cyclesHistoryTime[c] = Monitor::getTotalChargeDischargeTimeSec();
    cyclesHistoryCapacity[c] = AnalogInputs::getRealValue(AnalogInputs::Cout);
}
