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
#include "Settings.h"
#include "Utils.h"
#include "AnalogInputs.h"
#include "memory.h"
#include "atomic.h"

/*
 * Adjustable power supply (CC/CV):
 *  - voltage set point  = Strategy::endV  (battery.Vc_per_cell, cells = 1)
 *  - current limit      = Strategy::maxI  (battery.Ic), clamped by settings.maxIc
 *                         and by the power limit settings.maxPc / Vset
 *
 * The hardware regulates the output current (PWM value -> current set point),
 * so the output voltage is regulated by a firmware PI controller which is
 * executed from the ADC interrupt (see AnalogInputsADC, 200W).
 * The controller output (MV) is the SMPS PWM value, limited by the PWM value
 * corresponding to the (limited) current (constant current mode).
 *
 * error = setpoint - vout (in mV, both values are calibrated),
 * MV    = Kp * error + integral(error), in SMPS PWM counts.
 *
 * The voltage is measured through the same calibration as the display
 * (calibrateValue(Vout_plus_pin) - calibrateValue(Vout_minus_pin)), so the
 * regulator does not depend on the calibration curves of the two pins
 * being identical (e.g. after "expert" calibration).
 * Gains are powers of two (shifts): ~400 PWM counts per 0.1 A.
 * The Vout ADC is 16-bit left-adjusted: ~1385 counts per 1 V (~0.72 mV per count), so the
 * error in mV is scaled by 11/8 (~1.375) to keep the same gain as the former ADC-count loop.
 */
#define PS_ERR_SCALE_NUM 11
#define PS_ERR_SCALE_SHIFT 3
#ifndef PS_P_SHIFT
#define PS_P_SHIFT 1        // P: p = e >> PS_P_SHIFT (e = error * 11/8, ADC-count units)
#endif
#ifndef PS_I_SHIFT
#define PS_I_SHIFT 3        // I when below set point: i += e >> PS_I_SHIFT per update
#endif
#ifndef PS_I_DOWN_SHIFT
#define PS_I_DOWN_SHIFT 0   // I when above set point: i += e >> PS_I_DOWN_SHIFT (fast unwinding)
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
    volatile uint16_t i_setpointV_ = 0;     // Vout set point (mV)
    volatile uint16_t i_offV_ = 0;          // switch the output off when Vout >= this (mV)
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

    // output voltage in mV, calibrated (same way as the displayed Vout)
    inline uint16_t readVoutMv()
    {
        uint16_t plus  = AnalogInputs::calibrateValue(AnalogInputs::Vout_plus_pin,
                AnalogInputs::getADCValue(AnalogInputs::Vout_plus_pin));
        uint16_t minus = AnalogInputs::calibrateValue(AnalogInputs::Vout_minus_pin,
                AnalogInputs::getADCValue(AnalogInputs::Vout_minus_pin));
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

        //effective current limit: requested, settings.maxIc and the power limit
        AnalogInputs::ValueType ilimit = Strategy::maxI;
        if(ilimit > settings.maxIc)
            ilimit = settings.maxIc;
        AnalogInputs::ValueType ip = AnalogInputs::evalI(settings.maxPc, vend);
        if(ip < ilimit)
            ilimit = ip;

        AnalogInputs::ValueType itrip = ilimit + PS_OVER_CURRENT_MARGIN;
        AnalogInputs::ValueType itrip2 = ilimit + ilimit / 2;
        if(itrip2 > itrip)
            itrip = itrip2;
        if(itrip > MAX_CHARGE_I + PS_HW_CURRENT_MARGIN)
            itrip = MAX_CHARGE_I + PS_HW_CURRENT_MARGIN;

        AnalogInputs::ValueType voff = vend + PS_OFF_MARGIN;
        if(voff > MAX_CHARGE_V)
            voff = MAX_CHARGE_V;

        uint16_t mvLimit = AnalogInputs::reverseCalibrateValue(AnalogInputs::IsmpsSet, ilimit);
        uint16_t trip    = AnalogInputs::reverseCalibrateValue(AnalogInputs::Ismps, itrip);

        ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
            i_setpointV_ = vend;
            i_offV_ = voff;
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

        uint16_t vout = readVoutMv();
        uint16_t prevVout = i_prevVout_;
        i_prevVout_ = vout;

        int32_t err = (int32_t)i_setpointV_ - (int32_t)vout;
        int32_t e = (err * PS_ERR_SCALE_NUM) >> PS_ERR_SCALE_SHIFT;
        int32_t p = e >> PS_P_SHIFT;
        int32_t i = i_integral_ + (e >> ((err >= 0) ? PS_I_SHIFT : PS_I_DOWN_SHIFT));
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
            if(vout >= i_offV_ && vout > prevVout) {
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
            if(i_cooldown_ == 0 && readVoutMv() <= i_setpointV_) {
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
