/*
    cheali-charger - open source firmware for a variety of LiPo chargers
    Copyright (C) 2013  Paweł Stawicki. All right reserved.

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
#include "PowerSupplyStrategy.h"
#include "SMPS.h"
#include "Hardware.h"
#include "ProgramData.h"
#include "Program.h"
#include "Utils.h"
#include "AnalogInputs.h"
#include "memory.h"
#include "atomic.h"

/*
 * Adjustable power supply (CC/CV):
 *  - voltage set point  = Strategy::endV  (battery.Vc_per_cell, cells = 1)
 *  - current limit      = Strategy::maxI  (battery.Ic)
 *
 * The hardware regulates the output current (PWM value -> current set point),
 * so the output voltage is regulated by a firmware PI controller which is
 * executed from the ADC interrupt (see AnalogInputsADC, 200W).
 * The controller output (MV) is the SMPS PWM value, limited by the PWM value
 * corresponding to Strategy::maxI (constant current mode).
 *
 * error = setpoint - vout (in Vout ADC counts),
 * MV    = Kp * error + integral(error).
 */
/*
 * The error is measured in Vout ADC counts: ~28 counts per 1 V (5 V ~ 141 counts),
 * the controller output (MV) is a SMPS PWM value: ~142 counts per 0.1 A.
 * Gains are expressed as divisors in ADC counts (integer math, no fractional part),
 * so the regulator must react to errors of a few counts (fractions of a volt).
 */
#ifndef PS_P_DIV
#define PS_P_DIV 2          // P: p = error / PS_P_DIV (0.5 PWM count per ADC count)
#endif
#ifndef PS_I_DIV
#define PS_I_DIV 8          // I when below set point: i += error / PS_I_DIV per update
#endif
#ifndef PS_I_DOWN_DIV
#define PS_I_DOWN_DIV 1     // I when above set point: i += error / PS_I_DOWN_DIV (fast unwinding)
#endif

// current cutoff: max(maxI + 1A, maxI * 3/2), limited to MAX_CHARGE_I + 1A
#define PS_OVER_CURRENT_MARGIN  ANALOG_AMP(1.000)
#define PS_HW_CURRENT_MARGIN    ANALOG_AMP(1.000)
// number of consecutive ADC updates over the current trip to confirm an error
#define PS_OVER_CURRENT_COUNT   8
// max PWM value change per ADC update (soft-start / slew rate limit);
// ~0.011 A per update with the default IsmpsSet calibration (142 counts / 0.1 A)
#define PS_MAX_PWM_STEP         16
// no-load protection: switch the output off when the PI already asks for zero current,
// Vout >= Vset + margin and Vout is still rising (with a load Vout falls at zero PWM,
// so the protection does not trigger); re-enabled automatically when Vout drops to Vset
#define PS_OFF_MARGIN           ANALOG_VOLT(0.300)
// number of consecutive ADC updates to confirm the output-off condition
#define PS_OFF_COUNT            1
// number of ADC updates to wait before re-enabling the output (cooldown, ~0.6 s)
#define PS_REENABLE_COOLDOWN    50

namespace PowerSupplyStrategy {

    const Strategy::VTable vtable PROGMEM = {
        powerOn,
        powerOff,
        doStrategy
    };

    // prefix "i_" - accessed from the ADC interrupt
    volatile bool i_active_ = false;
    volatile bool i_overCurrent_ = false;
    volatile bool i_outputOn_ = false;      // charger output pin state (latched off by no-load protection)
    volatile uint16_t i_setpointAdc_ = 0;   // Vout set point (ADC counts)
    volatile uint16_t i_offAdc_ = 0;        // latch output off when Vout >= this (ADC counts)
    volatile uint16_t i_mvLimit_ = 0;       // current limit (PWM value)
    volatile uint16_t i_ismpsTripAdc_ = 0;  // overcurrent trip (Ismps ADC counts)
    volatile int32_t i_integral_ = 0;
    volatile int32_t i_mv_ = 0;             // current PWM value (for slew rate limit)
    volatile uint8_t i_overCurrentCnt_ = 0;
    volatile uint8_t i_offCnt_ = 0;
    volatile uint16_t i_prevVout_ = 0;      // previous Vout sample (for the rising voltage check)
    volatile uint16_t i_cooldown_ = 0;      // ADC updates left before the output can be re-enabled

    uint16_t lastEndV_ = 0;
    uint16_t lastMaxI_ = 0;

    inline uint16_t readVoutAdc()
    {
        uint16_t plus  = AnalogInputs::getADCValue(AnalogInputs::Vout_plus_pin);
        uint16_t minus = AnalogInputs::getADCValue(AnalogInputs::Vout_minus_pin);
        return (plus > minus) ? (plus - minus) : 0;
    }

    void updateSetpoints()
    {
        if(lastEndV_ == Strategy::endV && lastMaxI_ == Strategy::maxI)
            return;
        lastEndV_ = Strategy::endV;
        lastMaxI_ = Strategy::maxI;

        AnalogInputs::ValueType vend = Strategy::endV;
        if(vend > MAX_CHARGE_V)
            vend = MAX_CHARGE_V;

        AnalogInputs::ValueType itrip = Strategy::maxI + PS_OVER_CURRENT_MARGIN;
        AnalogInputs::ValueType itrip2 = Strategy::maxI + Strategy::maxI / 2;
        if(itrip2 > itrip)
            itrip = itrip2;
        if(itrip > MAX_CHARGE_I + PS_HW_CURRENT_MARGIN)
            itrip = MAX_CHARGE_I + PS_HW_CURRENT_MARGIN;

        AnalogInputs::ValueType voff = vend + PS_OFF_MARGIN;
        if(voff > MAX_CHARGE_V)
            voff = MAX_CHARGE_V;

        uint16_t setpoint = AnalogInputs::reverseCalibrateValue(AnalogInputs::Vout_plus_pin, vend);
        uint16_t offLevel = AnalogInputs::reverseCalibrateValue(AnalogInputs::Vout_plus_pin, voff);
        uint16_t mvLimit  = AnalogInputs::reverseCalibrateValue(AnalogInputs::IsmpsSet, Strategy::maxI);
        uint16_t trip     = AnalogInputs::reverseCalibrateValue(AnalogInputs::Ismps, itrip);

        ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
            i_setpointAdc_ = setpoint;
            i_offAdc_ = offLevel;
            i_mvLimit_ = mvLimit;
            i_ismpsTripAdc_ = trip;
        }
    }

    void powerOn()
    {
        lastEndV_ = 0;
        lastMaxI_ = 0;
        ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
            i_integral_ = 0;
            i_mv_ = 0;
            i_overCurrentCnt_ = 0;
            i_overCurrent_ = false;
            i_offCnt_ = 0;
            i_cooldown_ = 0;
            i_prevVout_ = 0;
        }
        SMPS::powerOn();
        SMPS::setValueRaw(0);
        i_outputOn_ = true;
        updateSetpoints();
        i_active_ = true;
    }

    void powerOff()
    {
        i_active_ = false;
        SMPS::powerOff();
    }

    void adcUpdate()
    {
        if(!i_active_)
            return;

        if(!i_outputOn_) {
            // output is switched off by the no-load protection (re-enabled from doStrategy());
            // with output disabled the Ismps input can float high, so skip the trip check
            i_overCurrentCnt_ = 0;
            if(i_cooldown_ > 0)
                i_cooldown_--;
            return;
        }

        uint16_t ismps = AnalogInputs::getADCValue(AnalogInputs::Ismps);
        if(ismps >= i_ismpsTripAdc_) {
            if(++i_overCurrentCnt_ >= PS_OVER_CURRENT_COUNT) {
                i_overCurrent_ = true;
                i_active_ = false;
                i_outputOn_ = false;
                SMPS::setValueRaw(0);
                hardware::setChargerOutput(false);
                return;
            }
        } else {
            i_overCurrentCnt_ = 0;
        }

        uint16_t vout = readVoutAdc();
        uint16_t prevVout = i_prevVout_;
        i_prevVout_ = vout;

        int32_t err = (int32_t)i_setpointAdc_ - (int32_t)vout;
        int32_t p = err / PS_P_DIV;
        int32_t kiDiv = (err >= 0) ? PS_I_DIV : PS_I_DOWN_DIV;
        int32_t i = i_integral_ + err / kiDiv;
        int32_t mv = p + i;
        int32_t mvLimit = i_mvLimit_;

        if(mv > mvLimit) {
            mv = mvLimit;
            i = mvLimit - p;
        } else if(mv < 0) {
            mv = 0;
            i = -p;
        }

        //slew rate limit (soft-start); decreasing is not limited.
        //The integral is clamped to the slew-limited value as well, otherwise it winds up
        //during the ramp and produces a large current/voltage overshoot afterwards.
        int32_t prev = i_mv_;
        if(mv > prev + PS_MAX_PWM_STEP) {
            mv = prev + PS_MAX_PWM_STEP;
            i = mv - p;
        }

        if(mv <= 0) {
            i_mv_ = 0;
            SMPS::setValueRaw(0);
            if(vout >= i_offAdc_ && vout > prevVout) {
                // zero current command, Vout above Vset + margin and still rising:
                // no load (with a load Vout falls at zero PWM). PWM=0 alone leaves a
                // residual current in the 200W SMPS, so switch the output off to
                // stop the no-load runaway
                if(++i_offCnt_ >= PS_OFF_COUNT) {
                    i_overCurrentCnt_ = 0;
                    i_offCnt_ = 0;
                    i_cooldown_ = PS_REENABLE_COOLDOWN;
                    hardware::setChargerOutput(false);
                    i_outputOn_ = false;
                }
            } else {
                i_offCnt_ = 0;
                i_integral_ = i;
            }
            return;
        }
        i_offCnt_ = 0;

        i_integral_ = i;
        i_mv_ = mv;
        SMPS::setValueRaw((uint16_t)mv);
    }

    Strategy::statusType doStrategy()
    {
        if(i_overCurrent_) {
            Program::stopReason = Monitor::string_outputCurrentToHigh;
            return Strategy::ERROR;
        }
        updateSetpoints();
        if(!i_outputOn_) {
            if(SMPS::isPowerOn()) {
                // output is switched off by the no-load protection: stop the SMPS as well,
                // so the analog inputs report Iout = 0 instead of the floating Ismps level (~2.3 A)
                SMPS::powerOff();
            }
            if(i_cooldown_ == 0 && readVoutAdc() <= i_setpointAdc_) {
                // Vout dropped back to the set point (load present): re-enable the output
                ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
                    i_integral_ = 0;
                    i_mv_ = 0;
                    i_overCurrentCnt_ = 0;
                    i_offCnt_ = 0;
                }
                SMPS::powerOn();
                SMPS::setValueRaw(0);
                i_outputOn_ = true;
            }
        }
        return Strategy::RUNNING;
    }
}
