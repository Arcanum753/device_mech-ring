// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Samuil Germanovich Arkanum (https://t.me/Arcanum7)
#include "core_web/FSWebServerLib.h"

#include "core_json/core_json.h"

#include "device_mech-ring.h"
#include "core_sys/eertos.h"
#include "core_sys/core_sys.h"

#include "core_terminal/core_terminal.h"
#include "core_terminal/ErriezSerialTerminal.h"
#include "core_led/core_led.h"
#include "core_state/core_state.h"

#if defined(ESP8266)
#include <avr/pgmspace.h>
#endif

// ============================================================
// Глобальные объекты и переменные
// ============================================================

DPDR GoToTaskAfterStepRing = Idle_task;

volatile uint16_t step_time = RINGMECH_SPEED_DEFAULT;

// Время последнего шага (для детектора занятости ядра в MechMoveStepDown)
static uint32_t _lastStepDownUs = 0;

// Паттерн светодиодной индикации ошибки (кассета модуля)
static const char patDevError[] PROGMEM = LED_PATTERN_DEV_ERROR;

// ============================================================
// Светодиодная индикация ошибки устройства
// ============================================================
void CLASS_DEVICE_RINGMECH::ledMacrosRingMechError() {
    ledSetState(LED_PRIO_DEV, patDevError, -1);
}

// ============================================================
// Глобальный busy: аренда на время работы механизма
// ============================================================
bool CLASS_DEVICE_RINGMECH::RingLeaseAcquire() {
    if (device_mech_ring._ringSessionActive) { return true; }
    if (!core_state.busyAcquire(RINGMECH_BUSY_OWNER, RINGMECH_BUSY_LEASE_MS)) { return false; }
    device_mech_ring._ringSessionActive = true;
    return true;
}

void CLASS_DEVICE_RINGMECH::RingLeaseRelease() {
    if (!device_mech_ring._ringSessionActive) { return; }
    device_mech_ring._ringSessionActive = false;
    device_mech_ring._ringRetryPending = false;
    core_state.busyRelease(RINGMECH_BUSY_OWNER);
}

// Принудительная остановка текущей сессии механизма (сброс, уход из WORK).
void CLASS_DEVICE_RINGMECH::RingStopAndRelease() {
    device_mech_ring._mechControlSteps = 0;
    device_mech_ring._mechTurnTarget = 0;
    device_mech_ring._ringStatus = RING_STATUS_IDLE;
    device_mech_ring._ringRetryPending = false;
    device_mech_ring._ringHomePending = false;
    GoToTaskAfterStepRing = Idle_task;
    RingLeaseRelease();
}

bool CLASS_DEVICE_RINGMECH::RingManualAcquire() {
    if (device_mech_ring._ringSessionActive) { return false; }
    if (device_mech_ring._ringStatus == RING_STATUS_HOMING
        || device_mech_ring._ringStatus == RING_STATUS_COUNTING
        || device_mech_ring._ringStatus == RING_STATUS_TURN) {
        return false;
    }
    if (!RingLeaseAcquire()) { return false; }
    device_mech_ring._ringHomePending = false;
    device_mech_ring._ringRetryPending = false;
    device_mech_ring._ringStatus = RING_STATUS_IDLE;
    return true;
}

String CLASS_DEVICE_RINGMECH::RingBusyText() {
    return core_state.busyErrorText();
}

// ============================================================
// Время из источника
// ============================================================
time_t CLASS_DEVICE_RINGMECH::getCurrentTime() {
    // Единый источник времени — подсистема виртуального времени core_sys.
    return core_sys.timeNow();
}

// ============================================================
// Инициализация GPIO
// ============================================================
void CLASS_DEVICE_RINGMECH::MechInitGPIOs() {
    pinMode(RINGMECH_STEP, OUTPUT);
    pinMode(RINGMECH_EN,   OUTPUT);

    pinMode(RINGMECH_SENS, INPUT_PULLUP);
    digitalWrite(RINGMECH_STEP, LOW);
    digitalWrite(RINGMECH_EN, HIGH);
}

// ============================================================
// Генератор шага A4988
// ============================================================
void CLASS_DEVICE_RINGMECH::MechMoveStepDown() {
    if (device_mech_ring._ringSessionActive) {
        core_state.busyRenew(RINGMECH_BUSY_OWNER);
    }
    digitalWrite(RINGMECH_STEP, HIGH);
    uint32_t stepDelayMs = step_time;

    // Проверка занятости ядра: если предыдущий цикл шага (HIGH->LOW->задача)
    // занял заметно больше штатного времени — планировщик/таймеры задерживались
    // (сеть, веб, чтение FS). Тогда следующую фазу откладываем, механизм
    // «встаёт» на паузу; логика при этом не меняется.
    // bool coreBusy = false;
    // if (_lastStepDownUs != 0) {
    //     uint32_t gapMs = (micros() - _lastStepDownUs) / 1000UL;
    //     if ((gapMs > RINGMECH_STEP_GAP_BUSY_MS) && (gapMs < RINGMECH_STEP_GAP_RESET_MS)) {
    //         coreBusy = true;
    //     }
    // }
    // if (coreBusy) {
    //     // Пауза из-за занятости ядра. Сбрасываем базу отсчёта: собственная
    //     // пауза не должна восприниматься как новая занятость на следующем шаге.
    //     stepDelayMs = RINGMECH_STEP_BUSY_MS;
    //     _lastStepDownUs = 0;
    // } 
    // else {
    //     _lastStepDownUs = micros();
    // }
    SetTimerTask(MechMoveStepUp, stepDelayMs);
}
void CLASS_DEVICE_RINGMECH::MechMoveStepUp() {
    digitalWrite(RINGMECH_STEP, LOW);
    SetTimerTask(GoToTaskAfterStepRing, step_time);
}

// ============================================================
// Хоминг — поиск метки сенсора
// ============================================================

void CLASS_DEVICE_RINGMECH::MechHomeSetup() {
    digitalWrite(RINGMECH_SENS_LED, HIGH);
    if (SENS_TRIGGERED) { MechHomeEndOk(); return; }
    device_mech_ring._ringStatus = RING_STATUS_HOMING;
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    digitalWrite(RINGMECH_EN, LOW);
    device_mech_ring._mechControlSteps = 0;
    GoToTaskAfterStepRing = MechHomeTask;
    SetTask(MechMoveStepDown);
    step_time = RINGMECH_SPEED_DEFAULT;
}

void CLASS_DEVICE_RINGMECH::MechHomeTask() {
    if (device_mech_ring._ringStatus != RING_STATUS_HOMING) { return; }

    // Светодиод сенсоров общий с часовым механизмом (GPIO 27).
    // Включаем на каждой итерации, чтобы он не был сброшен логикой часов.
    digitalWrite(RINGMECH_SENS_LED, HIGH);

    if (device_mech_ring._mechControlSteps > device_mech_ring._config.errorLimitSteps) { MechHomeEndFail(); return; }
    if (SENS_TRIGGERED) { MechHomeEndOk(); return; }
    device_mech_ring._mechControlSteps++;
    GoToTaskAfterStepRing = MechHomeTask;
    SetTask(MechMoveStepDown);
}

void CLASS_DEVICE_RINGMECH::MechHomeEndOk() {
    device_mech_ring._ringStatus = RING_STATUS_IDLE;
    ledClearState(LED_PRIO_DEV);
    GoToTaskAfterStepRing = Idle_task;
    device_mech_ring._mechControlSteps = 0;
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    digitalWrite(RINGMECH_EN, HIGH);
    digitalWrite(RINGMECH_SENS_LED, LOW);

    if (device_mech_ring._config.enable_status == RING_MODE_WORK) {
        if (device_mech_ring._config.stepsPerRevolution == 0) { SetTask(MechCountStepsSetup); }
        if (device_mech_ring._config.stepsPerRevolution != 0) { RingLeaseRelease(); }
    } else {
        RingLeaseRelease();
    }
    DEBUGRINGMECH("MechHome: done, sensor found\r\n");
}

void CLASS_DEVICE_RINGMECH::MechHomeEndFail() {
    device_mech_ring._ringStatus = RING_ERROR_NO_MECH;
    ledMacrosRingMechError();
    GoToTaskAfterStepRing = Idle_task;
    digitalWrite(RINGMECH_EN, HIGH);
    digitalWrite(RINGMECH_SENS_LED, LOW);
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    DEBUGRINGMECH("MechHome: RING_ERROR_NO_MECH (%d steps)\r\n", device_mech_ring._mechControlSteps);
    device_mech_ring._mechControlSteps = 0;
    RingLeaseRelease();
}

// ============================================================
// Подсчёт шагов на оборот (калибровка)
// ============================================================

void CLASS_DEVICE_RINGMECH::MechCountStepsSetup() {
    device_mech_ring._ringStatus = RING_STATUS_COUNTING;
    digitalWrite(RINGMECH_SENS_LED, HIGH);
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    digitalWrite(RINGMECH_EN, LOW);
    device_mech_ring._mechControlSteps = 0;
    GoToTaskAfterStepRing = MechCountStepsTask;
    SetTask(MechMoveStepDown);
    step_time = RINGMECH_SPEED_DEFAULT;
}

void CLASS_DEVICE_RINGMECH::MechCountStepsTask() {
    if (device_mech_ring._ringStatus != RING_STATUS_COUNTING) { return; }

    // Светодиод сенсоров общий с часовым механизмом (GPIO 27).
    // Включаем на каждой итерации, чтобы он не был сброшен логикой часов.
    digitalWrite(RINGMECH_SENS_LED, HIGH);

    if (device_mech_ring._mechControlSteps >= device_mech_ring._config.errorLimitSteps) { MechCountStepsFail(); return; }
    if (SENS_TRIGGERED && device_mech_ring._mechControlSteps > RINGMECH_MIN_STEPS_GAP) { MechCountStepsOk(); return; }
    device_mech_ring._mechControlSteps++; 
    GoToTaskAfterStepRing = MechCountStepsTask;
    SetTask(MechMoveStepDown);
}

void CLASS_DEVICE_RINGMECH::MechCountStepsOk() {
    DEBUGRINGMECH("%s\r\n", __FUNCTION__);
    ledClearState(LED_PRIO_DEV);
    digitalWrite(RINGMECH_EN, HIGH);
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    digitalWrite(RINGMECH_SENS_LED, LOW);
    device_mech_ring._config.stepsPerRevolution = device_mech_ring._mechControlSteps;
    if (device_mech_ring._mechControlSteps != 0) { device_mech_ring.saveConfig(); }
    GoToTaskAfterStepRing = Idle_task;
    device_mech_ring._mechControlSteps = 0;
    DEBUGRINGMECH("MechCountSteps: %d steps\r\n", device_mech_ring._config.stepsPerRevolution);
    device_mech_ring._ringStatus = RING_STATUS_IDLE;
    RingLeaseRelease();
}

void CLASS_DEVICE_RINGMECH::MechCountStepsFail() {
    DEBUGRINGMECH("MechCountSteps: RING_ERROR_NO_MECH\r\n");
    device_mech_ring._ringStatus = RING_ERROR_NO_MECH;
    ledMacrosRingMechError();
    GoToTaskAfterStepRing = Idle_task;
    device_mech_ring._mechControlSteps = 0;
    digitalWrite(RINGMECH_EN, HIGH);
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    digitalWrite(RINGMECH_SENS_LED, LOW);
    RingLeaseRelease();
}

// ============================================================
// Вращение на N оборотов (r-turn)
// ============================================================

void CLASS_DEVICE_RINGMECH::MechTurnNCount() {
    if (device_mech_ring._ringStatus != RING_STATUS_IDLE ) { return; }
    if (device_mech_ring._mechTurnTarget == 0) { return; }
    if (device_mech_ring._ringSessionActive) {
        core_state.busyRenew(RINGMECH_BUSY_OWNER);
    }
    DEBUGRINGMECH("MechTurn: %d \r\n", device_mech_ring._mechTurnTarget);
    SetTask(MechTurnNSetup);
    device_mech_ring._mechTurnTarget --;
}

void CLASS_DEVICE_RINGMECH::MechTurnNSetup() {
    device_mech_ring._ringStatus = RING_STATUS_TURN;
    digitalWrite(RINGMECH_SENS_LED, HIGH);
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    digitalWrite(RINGMECH_EN, LOW);
    device_mech_ring._mechControlSteps = 0;
    GoToTaskAfterStepRing = MechTurnNTask;
    SetTask(MechMoveStepDown);
    step_time = RINGMECH_SPEED_DEFAULT;
}


void CLASS_DEVICE_RINGMECH::MechTurnNTask() {
    if (device_mech_ring._ringStatus != RING_STATUS_TURN) { return; }
    if (device_mech_ring._ringSessionActive) {
        core_state.busyRenew(RINGMECH_BUSY_OWNER);
    }

    // Светодиод сенсоров общий с часовым механизмом (GPIO 27).
    // Включаем на каждой итерации, чтобы он не был сброшен логикой часов.
    digitalWrite(RINGMECH_SENS_LED, HIGH);

    if (SENS_TRIGGERED && device_mech_ring._mechControlSteps > RINGMECH_MIN_STEPS_GAP) { MechTurnNEndOk(); return; }
    if (device_mech_ring._mechControlSteps > device_mech_ring._config.errorLimitSteps) { MechTurnNEndFail(); return; }
    
    device_mech_ring._mechControlSteps++;
    GoToTaskAfterStepRing = MechTurnNTask;

    if ( device_mech_ring._mechControlSteps == device_mech_ring._config.firstPosition  ) { 
        if (device_mech_ring._ringSessionActive) {
            core_state.busyRenew(RINGMECH_BUSY_OWNER);
        }
        SetTimerTask(MechMoveStepDown, device_mech_ring._config.ringPauseOne); 
    }
    else { SetTask(MechMoveStepDown); }
}

void CLASS_DEVICE_RINGMECH::MechTurnNEndOk() {
    digitalWrite(RINGMECH_EN, HIGH);
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    digitalWrite(RINGMECH_SENS_LED, LOW);
    ledClearState(LED_PRIO_DEV);
    GoToTaskAfterStepRing = Idle_task;
    device_mech_ring._mechControlSteps = 0;
    device_mech_ring._ringStatus = RING_STATUS_IDLE;
    if (device_mech_ring._mechTurnTarget == 0) {
        RingLeaseRelease();
        return;
    }
    if (device_mech_ring._ringSessionActive) {
        core_state.busyRenew(RINGMECH_BUSY_OWNER);
    }
    SetTimerTask(MechTurnNCount, device_mech_ring._config.ringPauseTwo);
}

void CLASS_DEVICE_RINGMECH::MechTurnNEndFail() {
    DEBUGRINGMECH("MechTurn: fail at step %d, turn %d\r\n", device_mech_ring._mechControlSteps, device_mech_ring._mechTurnTarget);
    digitalWrite(RINGMECH_EN, HIGH);
    device_mech_ring._sensorState = digitalRead(RINGMECH_SENS);
    digitalWrite(RINGMECH_SENS_LED, LOW);
    GoToTaskAfterStepRing = Idle_task;
    device_mech_ring._mechControlSteps = 0;
    device_mech_ring._ringStatus = RING_ERROR_NO_MECH;
    ledMacrosRingMechError();
    RingLeaseRelease();
}

// ============================================================
// Периодический опрос (Wheel rotation in WORK mode)
// ============================================================
void CLASS_DEVICE_RINGMECH::RingPollTask() {
    SetTimerTask(RingPollTask, device_mech_ring._config.pollInterval * 1000UL);
    if (device_mech_ring._config.enable_status != RING_MODE_WORK) { return; }
    if (device_mech_ring._ringHomePending) { return; }
    if (device_mech_ring._ringSessionActive) { return; }
    if (device_mech_ring._ringStatus != RING_STATUS_IDLE) { return; }

    time_t t = device_mech_ring.getCurrentTime();
    
    if (t == 0) { return; }
    uint8_t hourBegin = device_mech_ring._config.time_begin;
    uint8_t hourEnd = device_mech_ring._config.time_end;
    uint8_t timeNowHour = (uint8_t)hour(t) ;
    uint8_t timeNowMin = (uint8_t)minute(t) ;

    if (timeNowHour < hourBegin || timeNowHour > hourEnd) { return; } // мы НЕ в рабочем диапазоне
    if (device_mech_ring._timeHourPrev == timeNowHour){ return; } // час новый.
    if (timeNowMin != 0) { return; }

    // В начале часа: час помечаем только после фактического получения аренды.
    if (!RingLeaseAcquire()) {
        if (!device_mech_ring._ringRetryPending) {
            device_mech_ring._ringRetryPending = true;
            SetTimerTask(RingBusyRetryTask, RINGMECH_BUSY_RETRY_MS);
        }
        DEBUGRINGMECH("minute 0 busy: %s\r\n", RingBusyText().c_str());
        return;
    }
    RingStrikeStart(timeNowHour);
}

void CLASS_DEVICE_RINGMECH::RingBusyRetryTask() {
    if (!device_mech_ring._ringRetryPending) { return; }
    device_mech_ring._ringRetryPending = false;
    if (device_mech_ring._config.enable_status != RING_MODE_WORK) { return; }
    if (device_mech_ring._ringHomePending) { return; }
    if (device_mech_ring._ringSessionActive) { return; }
    if (device_mech_ring._ringStatus != RING_STATUS_IDLE) { return; }

    time_t t = device_mech_ring.getCurrentTime();
    if (t == 0) { return; }
    uint8_t hourBegin = device_mech_ring._config.time_begin;
    uint8_t hourEnd = device_mech_ring._config.time_end;
    uint8_t timeNowHour = (uint8_t)hour(t);
    uint8_t timeNowMin = (uint8_t)minute(t);

    if (timeNowHour < hourBegin || timeNowHour > hourEnd) { return; }
    if (device_mech_ring._timeHourPrev == timeNowHour) { return; }
    if (timeNowMin != 0) { return; } // минута 0 закончилась — час пропускается

    if (!RingLeaseAcquire()) {
        device_mech_ring._ringRetryPending = true;
        SetTimerTask(RingBusyRetryTask, RINGMECH_BUSY_RETRY_MS);
        return;
    }
    RingStrikeStart(timeNowHour);
}

void CLASS_DEVICE_RINGMECH::RingStrikeStart(uint8_t hourNow) {
    device_mech_ring._timeHourPrev = hourNow;
    device_mech_ring.CheckTime(hourNow);
    if (device_mech_ring._mechTurnTarget == 0) {
        RingLeaseRelease();
        return;
    }
    DEBUGRINGMECH("strike hour %u: %u turns\r\n", (unsigned)hourNow,
                  (unsigned)device_mech_ring._mechTurnTarget);
    SetTask(MechTurnNCount);
}

void CLASS_DEVICE_RINGMECH::RingHomeRetryTask() {
    if (!device_mech_ring._ringHomePending) { return; }
    if (device_mech_ring._config.enable_status != RING_MODE_WORK) {
        device_mech_ring._ringHomePending = false;
        return;
    }
    if (!RingLeaseAcquire()) {
        SetTimerTask(RingHomeRetryTask, RINGMECH_BUSY_RETRY_MS);
        return;
    }
    device_mech_ring._ringHomePending = false;
    SetTask(MechHomeSetup);
}

void CLASS_DEVICE_RINGMECH::CheckTime (uint8_t _inH)	{
	if (_inH > HOURINCIRCLE)   { _inH -= HOURINCIRCLE; }
	_mechTurnTarget = _inH;
}

// ============================================================
// Терминальные команды
// ============================================================

void CLASS_DEVICE_RINGMECH::cmdEn() {
    bool en = digitalRead(RINGMECH_EN);
    digitalWrite(RINGMECH_EN, en == LOW ? HIGH : LOW);
    DBG_MOD("[D_CLOCKRING] ", "Driver: %s\r\n", en == LOW ? "OFF" : "ON");
}

void CLASS_DEVICE_RINGMECH::cmdSens() { DBG_MOD("[D_CLOCKRING] ", "SENS=%d\r\n", digitalRead(RINGMECH_SENS)); }
void CLASS_DEVICE_RINGMECH::cmdHome() {
    if (!RingManualAcquire()) {
        Serial.println(RingBusyText());
        return;
    }
    SetTask(MechHomeSetup);
}
void CLASS_DEVICE_RINGMECH::cmdCount() {
    if (!RingManualAcquire()) {
        Serial.println(RingBusyText());
        return;
    }
    SetTask(MechCountStepsSetup);
}
void CLASS_DEVICE_RINGMECH::cmdSave() { device_mech_ring.saveConfig(); }

void CLASS_DEVICE_RINGMECH::cmdTurn() {
    if (device_mech_ring._mechTurnTarget != 0
        || device_mech_ring._ringStatus == RING_STATUS_HOMING
        || device_mech_ring._ringStatus == RING_STATUS_COUNTING
        || device_mech_ring._ringStatus == RING_STATUS_TURN) {
        Serial.println(RingBusyText());
        return;
    }
    if (device_mech_ring._config.enable_status == RING_MODE_WORK) { DBG_MOD("[D_CLOCKRING] ", "Blocked: WORK mode\r\n"); return; }
    char *arg = term.getNext();
    if (arg == NULL) { DBG_MOD("[D_CLOCKRING] ", "Usage: ring trn <N>\r\n"); return; }
    uint16_t count = (uint16_t)atoi(arg);
    if (count == 0) { return; }
    if (!RingManualAcquire()) {
        Serial.println(RingBusyText());
        return;
    }
    device_mech_ring._mechTurnTarget = count;
    SetTask(MechTurnNCount);
}

void CLASS_DEVICE_RINGMECH::cmdMode() {
    uint8_t oldMode = device_mech_ring._config.enable_status;
    char *arg = term.getNext();
    if (arg == NULL) { device_mech_ring._config.enable_status = !device_mech_ring._config.enable_status; } 
    else {
        String s(arg);
        if (s == "dbg" || s == "debug")       { device_mech_ring._config.enable_status = RING_MODE_DEBUG; }
        else if (s == "work")                 { device_mech_ring._config.enable_status = RING_MODE_WORK; }
        else { DBG_MOD("[D_CLOCKRING] ", "Usage: ring mode [dbg|work]\r\n"); return; }
    }
    // Уход из WORK останавливает активную сессию и освобождает глобальный busy.
    if (oldMode == RING_MODE_WORK && device_mech_ring._config.enable_status != RING_MODE_WORK) {
        RingStopAndRelease();
    }
    DBG_MOD("[D_CLOCKRING] ", "Mode: %s\r\n", device_mech_ring._config.enable_status == RING_MODE_WORK ? "WORK" : "DEBUG");
}

void CLASS_DEVICE_RINGMECH::cmdStatus() {
    DBG_MOD("[D_CLOCKRING] ", "===== RingMech Status =====\r\n");
    DBG_MOD("[D_CLOCKRING] ", "_ringStatus:           %d\r\n",      device_mech_ring._ringStatus);
    DBG_MOD("[D_CLOCKRING] ", "_config.enable_status: %d\r\n",      device_mech_ring._config.enable_status);
    DBG_MOD("[D_CLOCKRING] ", "_config.stepsPerRevolution: %d\r\n", device_mech_ring._config.stepsPerRevolution);
    DBG_MOD("[D_CLOCKRING] ", "_config.pollInterval:  %d\r\n",      device_mech_ring._config.pollInterval);
    DBG_MOD("[D_CLOCKRING] ", "_config.errorLimitSteps: %d\r\n",    device_mech_ring._config.errorLimitSteps);
    DBG_MOD("[D_CLOCKRING] ", "_config.ringPauseOne:     %d\r\n",      device_mech_ring._config.ringPauseOne);
    DBG_MOD("[D_CLOCKRING] ", "_config.ringPauseTwo:     %d\r\n",      device_mech_ring._config.ringPauseTwo);
    DBG_MOD("[D_CLOCKRING] ", "_config.firstPosition: %d\r\n",      device_mech_ring._config.firstPosition);
    DBG_MOD("[D_CLOCKRING] ", "_config.time_begin:    %d\r\n",      device_mech_ring._config.time_begin);
    DBG_MOD("[D_CLOCKRING] ", "_config.time_end:      %d\r\n",      device_mech_ring._config.time_end);
    DBG_MOD("[D_CLOCKRING] ", "_mechControlSteps:     %d\r\n",      device_mech_ring._mechControlSteps);
    DBG_MOD("[D_CLOCKRING] ", "_mechTurnTarget:       %d\r\n",      device_mech_ring._mechTurnTarget);
    DBG_MOD("[D_CLOCKRING] ", "_sensorState:          %d\r\n",      device_mech_ring._sensorState);
    time_t t = device_mech_ring.getCurrentTime();
    if (t > 0) {
        char buf[12];
        snprintf(buf, sizeof(buf), "%02d:%02d", hour(t), minute(t));
        DBG_MOD("[D_CLOCKRING] ", "time: %s\r\n", buf);
    }
    DBG_MOD("[D_CLOCKRING] ", "SENS=%d STEP=%d EN=%d\r\n",
        digitalRead(RINGMECH_SENS),
        digitalRead(RINGMECH_STEP),
        digitalRead(RINGMECH_EN));
    DBG_MOD("[D_CLOCKRING] ", "=============================\r\n");
}

void CLASS_DEVICE_RINGMECH::cmdTime() {
    char *arg1 = term.getNext();
    if (arg1 == NULL) {
        DBG_MOD("[D_CLOCKRING] ", "time_begin=%d time_end=%d\r\n", device_mech_ring._config.time_begin, device_mech_ring._config.time_end);
        return;
    }
    uint8_t b = (uint8_t)atoi(arg1);
    if (b > 23) { DBG_MOD("[D_CLOCKRING] ", "Error: value must be 0-23\r\n"); return; }
    char *arg2 = term.getNext();
    if (arg2 == NULL) { DBG_MOD("[D_CLOCKRING] ", "Usage: ring time <begin> <end>\r\n"); return; }
    uint8_t e = (uint8_t)atoi(arg2);
    if (e > 23) { DBG_MOD("[D_CLOCKRING] ", "Error: value must be 0-23\r\n"); return; }
    if (b > e) { DBG_MOD("[D_CLOCKRING] ", "Error: begin must be <= end\r\n"); return; }
    device_mech_ring._config.time_begin = b;
    device_mech_ring._config.time_end   = e;
    DBG_MOD("[D_CLOCKRING] ", "OK\r\n");
}

// ============================================================
// Веб-эндпоинты ручного управления
// ============================================================

void CLASS_DEVICE_RINGMECH::cmdEnWeb(AsyncWebServerRequest *request) {
    cmdEn();
    request->send(200, "application/json", "{\"ok\":true}");
}
void CLASS_DEVICE_RINGMECH::cmdSensWeb(AsyncWebServerRequest *request) {
    JsonDocument doc;
    doc["SENS"]  = digitalRead(RINGMECH_SENS);
    String json;
    serializeJson(doc, json);
    request->send(200, "application/json", json);
}

void CLASS_DEVICE_RINGMECH::cmdHomeWeb(AsyncWebServerRequest *request) {
    if (device_mech_ring._config.enable_status == RING_MODE_WORK) { request->send(403, "application/json", "{\"error\":\"Blocked: WORK mode\"}"); return; }
    if (!RingManualAcquire()) { request->send(409, "text/plain", RingBusyText()); return; }
    SetTask(MechHomeSetup);
    request->send(200, "application/json", "{\"ok\":true}");
}
void CLASS_DEVICE_RINGMECH::cmdCountWeb(AsyncWebServerRequest *request) {
    if (device_mech_ring._config.enable_status == RING_MODE_WORK) { request->send(403, "application/json", "{\"error\":\"Blocked: WORK mode\"}"); return; }
    if (!RingManualAcquire()) { request->send(409, "text/plain", RingBusyText()); return; }
    SetTask(MechCountStepsSetup);
    request->send(200, "application/json", "{\"ok\":true}");
}
void CLASS_DEVICE_RINGMECH::cmdTurnWeb(AsyncWebServerRequest *request) {
    if (device_mech_ring._config.enable_status == RING_MODE_WORK) { request->send(403, "application/json", "{\"error\":\"Blocked: WORK mode\"}"); return; }
    if (!request->hasArg("count")) { request->send(400, "application/json", "{\"error\":\"Missing count\"}"); return; }
    if (device_mech_ring._mechTurnTarget != 0
        || device_mech_ring._ringStatus == RING_STATUS_HOMING
        || device_mech_ring._ringStatus == RING_STATUS_COUNTING
        || device_mech_ring._ringStatus == RING_STATUS_TURN) {
        request->send(409, "text/plain", RingBusyText());
        return;
    }
    uint16_t count = (uint16_t)request->arg("count").toInt();
    if (count == 0) { request->send(200, "application/json", "{\"ok\":true}"); return; }
    if (!RingManualAcquire()) { request->send(409, "text/plain", RingBusyText()); return; }
    device_mech_ring._mechTurnTarget = count;
    SetTask(MechTurnNCount);
    request->send(200, "application/json", "{\"ok\":true}");
}

void CLASS_DEVICE_RINGMECH::cmdStatusWeb(AsyncWebServerRequest *request) {
    JsonDocument doc;
    doc["_ringStatus"]            = device_mech_ring._ringStatus;
    doc["enable_status"]          = device_mech_ring._config.enable_status;
    doc["stepsPerRevolution"]     = device_mech_ring._config.stepsPerRevolution;
    doc["pollInterval"]           = device_mech_ring._config.pollInterval;
    doc["errorLimitSteps"]        = device_mech_ring._config.errorLimitSteps;
    doc["_mechControlSteps"]      = device_mech_ring._mechControlSteps;
    doc["_sensorState"]           = device_mech_ring._sensorState;
    doc["gpio_SENS"]              = digitalRead(RINGMECH_SENS);
    doc["gpio_STEP"]              = digitalRead(RINGMECH_STEP);
    doc["gpio_EN"]                = digitalRead(RINGMECH_EN);
    String json;
    serializeJson(doc, json);
    request->send(200, "application/json", json);
}

void CLASS_DEVICE_RINGMECH::cmdResetWeb(AsyncWebServerRequest *request) {
    RingStopAndRelease();
    ledClearState(LED_PRIO_DEV);
    request->send(200, "application/json", "{\"ok\":true}");
}
