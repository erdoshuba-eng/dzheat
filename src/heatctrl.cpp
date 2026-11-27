/*
 * heatctrl.cpp
 *
 *  Created on: Jan 25, 2026
 *      Author: huba
 *
 */

#include "heatctrl.h"
#include "config.h"

#define TDELTA 2 // +/- interval used as a buffer to control on/off at low temperatures
#define RELAY_DELAY 200 // delay, in ms, between two relay operation
#define TAP_SWITCH_TIME 60000UL // ms, time needed by the taps to switch completely between M1 and M2
#define GF_OVERRUN_TIME 180000UL // ms, the gas furnace's pump keeps running after switch off (TODO: measure it)
#define WF_MIN_TEMP 40 // the wood furnace is considered fired up (able to heat the buffer) above this

const char* stateHints[] = {
  "alapállapot",
  "kikapcsolt",
  "várakozó",
  "fás kazán -> ház",
  "puffer -> ház",
  "gáz kazán -> ház",
  "fás kazán -> puffer"
};
extern TTemperatureSensor temperatureSensors[];

THeatCtrl::THeatCtrl(String id, String name, String deviceId/*, uint8_t pumpGPIO*/)
:TDevice(id, DEV_FURNACE, "dz_heatctrl", name, deviceId) {
  _hsMode = "auto";
  _hsState = HS_NONE;
  _lastStateChange = 0;
  _heatingTheHouse = false;
  _errorLevel = 0;
  _simulationRunning = false;
  _simulationStep = 0;
  _outputs = {false, false, false, false};
  _tapsMoving = false;
  _tapsMovedAt = 0;
  _gfStopping = false;
  _gfStoppedAt = 0;
}

JsonDocument THeatCtrl::getState() const {
	JsonDocument doc;
	doc["id"] = _deviceId;
	doc["class"] = _type2;
  // doc["data"]["hsState"] = hsState;
  String hint = switchingHint();
  doc["data"]["hsStateHint"] = hint == "" ? String(stateHints[_hsState]) : String(stateHints[_hsState]) + " (" + hint + ")";
  // doc["data"]["hsMode"] = hsMode;
  doc["data"]["heatingTheHouse"] = _heatingTheHouse;
  doc["data"]["errorLevelHint"] = errorHint();
  if (_simulationRunning) {
    doc["data"]["simulation"] = String(_simulationStep + 1) + ". lépés";
  } else {
    doc["data"]["simulation"] = "";
  }
  JsonArray sensors = doc["sensors"].to<JsonArray>();
  for (int i = 0; i < temperatureSensorsCount; i++) {
    sensors.add(getTempSensorState(i));
  }
  sensors.add(wfp.getState());
  sensors.add(wbp.getState());
  sensors.add(gf.getState());
  sensors.add(tap1.getState());
  sensors.add(tap2.getState());
	return doc;
}

const char* THeatCtrl::errorHint() const {
  switch (_errorLevel) {
    case ERR_LOW: return "Figyelmeztetés";
    case ERR_HIGH: return "Kritikus";
  }
  return "";
}

/**
 * Describe what the current state change is waiting for (see applyOutputs), with the remaining time
 *
 * @returns {String} - empty if the outputs of the current state are applied
 */
String THeatCtrl::switchingHint() const {
  unsigned long now = millis();
  bool tapsToMove = tap1.getOpen() != _outputs.taps || tap2.getOpen() != _outputs.taps;
  if (tapsToMove && _gfStopping && now - _gfStoppedAt < GF_OVERRUN_TIME) {
    return "gáz kazán utókeringetés, " + String((GF_OVERRUN_TIME - (now - _gfStoppedAt)) / 1000 + 1) + " s";
  }
  if (_tapsMoving && now - _tapsMovedAt < TAP_SWITCH_TIME) {
    return "csapok váltása, " + String((TAP_SWITCH_TIME - (now - _tapsMovedAt)) / 1000 + 1) + " s";
  }
  return "";
}

const char* THeatCtrl::stateHint(uint8_t state) const {
  return stateHints[state];
}

void THeatCtrl::startSimulation() {
  if (_simulationRunning) { return; }
  _simulationRunning = true;
  _hsMode = "auto";
  _heatingTheHouse = false;
  storeTemperature("fás kazán", 24);
  storeTemperature("puffer fent", 25);
  storeTemperature("puffer lent", 25);
  setHsState(HS_PAUSED);
  _simulationStep = 0;
}

/*
step | 0  1  2  3  4  5  6  7  8  9 10 11 12 13 14 15
TWF  |24 60       89 30       80    30
TBT  |25       90       75                   30
TBB  |25    61 90       70                30
heat | 0                    1     0     1        0
state| 2  6  2              4  3  6  2  4     5  2
err  | 0        1  2  1  0
*/
void THeatCtrl::stepSimulation() {
  _simulationStep++;
//  Serial.printf("%d.\n", simulationStep);
  switch (_simulationStep) {
    case 1: storeTemperature("fás kazán", 60); break;
    case 2: storeTemperature("puffer lent", 61); break;
    case 3: storeTemperature("puffer fent", 90); storeTemperature("puffer lent", 90); break;
    case 4: storeTemperature("fás kazán", 89); break;
    case 5: storeTemperature("fás kazán", 30); break;
    case 6: storeTemperature("puffer fent", 75); storeTemperature("puffer lent", 70); break;
    case 7: _heatingTheHouse = true; break;
    case 8: storeTemperature("fás kazán", 80); break;
    case 9: _heatingTheHouse = false; break;
    case 10: storeTemperature("fás kazán", 30); break;
    case 11: _heatingTheHouse = true; break;
    case 12: storeTemperature("puffer lent", 30); break;
    case 13: storeTemperature("puffer fent", 30); break;
    case 14: _heatingTheHouse = false; break;
    case 15: _simulationRunning = false; break;
  }
}

JsonDocument cmdStartSimulation() {
	JsonDocument cmd;
	cmd["command"] = "simulation";
	cmd["label"] = "Szimuláció indítás";
	return cmd;
}

JsonDocument THeatCtrl::capabilities() {
	JsonDocument doc;
	JsonArray commands = doc.to<JsonArray>();
	commands.add(cmdStartSimulation());
	// commands.add(cmdSetRefTemp());
	// commands.add(cmdForceOn());
	return doc;
}

bool THeatCtrl::processCommand(JsonDocument &doc, String &response) {
	String command = doc["command"] | "";
	if (command == "capabilities") {
		JsonDocument capDoc = capabilities();
		serializeJson(capDoc, response);
		return true;
	}
	if (command == "simulation") {
		String mode = doc["params"]["mode"] | "";
        startSimulation();
		return true;
	// } else
	// if (command == "setRefTemp") {
	// 	float temperature = doc["params"]["temperature"].as<float>();
	// 	return setRefTemperature(temperature);
	// } else
	// if (command == "forceOn") {
	// 	Serial.println("force on, duration " + doc["params"]["duration"].as<String>());
	// 	uint32_t duration = doc["params"]["duration"].as<uint32_t>() | 20;
	// 	return forceOn(true, duration);
	}
	return false;
}

static unsigned long lastRelaySwitch = 0;

/**
 * Switch a relay, but at most one relay in RELAY_DELAY ms, without blocking the loop
 *   (switching the relays at the same time was suspected to restart the device)
 *
 * @returns {bool} - true if the relay is already in the requested state, false if it was
 *   switched now or it has to wait, the caller should try again in the next loop
 */
static bool switchGate(TGate &gate, bool open) {
  if (gate.getOpen() == open) { return true; }
  if (millis() - lastRelaySwitch < RELAY_DELAY) { return false; }
  gate.setOpen(open);
  lastRelaySwitch = millis();
  return false;
}

/**
 * Switch every relay off at startup: the gates start as closed, but their GPIO was not written yet
 *   (the relays are active on LOW, so until then they are on)
 */
void THeatCtrl::initOutputs() {
  TGate* gates[] = {&wfp, &wbp, &gf, &tap1, &tap2};
  for (TGate* gate : gates) {
    gate->setOpen(false, true);
    delay(RELAY_DELAY); // blocking is acceptable in setup()
  }
  // the taps may have started to move meanwhile, the pumps and the gas furnace must wait for them
  _tapsMoving = true;
  _tapsMovedAt = millis();
}

/**
 * Drive the relays towards the outputs requested by the current state, called in every loop.
 * 1. what is not needed is stopped right away
 * 2. the taps are moved, but only after the gas furnace's pump stopped circulating hot water
 * 3. the pumps and the gas furnace are started only after the taps switched completely,
 *    otherwise the water goes in the wrong direction (e.g. the gas furnace heats the buffer)
 * The relays are switched one by one (see switchGate), so a step may take several loops.
 */
void THeatCtrl::applyOutputs() {
  unsigned long now = millis();
  if (!_outputs.wfp && !switchGate(wfp, false)) { return; }
  if (!_outputs.wbp && !switchGate(wbp, false)) { return; }
  if (!_outputs.gf && !switchGate(gf, false)) { return; }

  if (_gfStopping && now - _gfStoppedAt >= GF_OVERRUN_TIME) { _gfStopping = false; }
  if (tap1.getOpen() != _outputs.taps || tap2.getOpen() != _outputs.taps) {
    if (_gfStopping) { return; }
    _tapsMoving = true;
    _tapsMovedAt = now; // the switching time is counted from the last tap relay switch
    if (!switchGate(tap1, _outputs.taps)) { return; }
    if (!switchGate(tap2, _outputs.taps)) { return; }
  }

  if (_tapsMoving) {
    if (now - _tapsMovedAt < TAP_SWITCH_TIME) { return; }
    _tapsMoving = false;
  }
  if (_outputs.wfp && !switchGate(wfp, true)) { return; }
  if (_outputs.wbp && !switchGate(wbp, true)) { return; }
  if (_outputs.gf && !switchGate(gf, true)) { return; }
}

/**
 * Change the state of the heating system
 */
void THeatCtrl::setHsState(uint8_t newState) {
  if (newState == _hsState) { return; }
  if (millis() - _lastStateChange < 500) { return; }
  HsOutputs out = {false, false, false, false}; // HS_OFF: everything is stopped, taps in M1
  switch (newState) {
    case HS_PAUSED:
      // kind of switch off, keep taps position, but stop pumps and gas furnace
      out.taps = _outputs.taps;
      break;
    case HS_WOOD_HOUSE:
      out.wfp = true;
      break;
    case HS_BUFFER_HOUSE:
      out.taps = true;
      out.wbp = true;
      break;
    case HS_GAS_HOUSE:
      out.gf = true;
      break;
    case HS_WOOD_BUFFER:
      out.taps = true;
      out.wfp = true;
      break;
    default:
      newState = HS_OFF;
      break;
  }
  if (_outputs.gf && !out.gf) {
    _gfStopping = true;
    _gfStoppedAt = millis();
  }
  _outputs = out;
  applyOutputs();

#ifdef DEBUG
  Serial.println();
  if (_simulationRunning) {
    Serial.printf("step: %u\n", _simulationStep);
  }
  String s = _heatingTheHouse ? "YES" : "NO";
  Serial.println("heating the house: " + s);
  Serial.printf("old state: (%u) ", _hsState);
  Serial.print(stateHint(_hsState));
  Serial.printf(", new state: (%u) ", newState);
  Serial.println(stateHint(newState));
  for (int i = 0; i < temperatureSensorsCount; i++) {
    Serial.print(temperatureSensors[i].name);
    Serial.print(": ");
    Serial.print(temperatureSensors[i].measuredValue);
    Serial.print(", ");
  }
  Serial.println();
#endif
  _hsState = newState;
  _lastStateChange = millis();
}

void THeatCtrl::manageSystem() {
  applyOutputs(); // finish the switching started by the last state change
  if (_hsMode == "auto") { // automatic command mode
    if (_heatingTheHouse) {
      if (T(iTWF) > TMin(iTWF) + TDELTA) {
        setHsState(HS_WOOD_HOUSE); // heating from the wood furnace
        return;
      }
      if (_hsState == HS_WOOD_HOUSE && T(iTWF) < TMin(iTWF) - TDELTA) {
        setHsState(HS_PAUSED); // switch off heating from the wood furnace
      }
      if (T(iTBT) > TMin(iTBT) + TDELTA) {
        setHsState(HS_BUFFER_HOUSE); // heating from the water buffer
        return;
      }
      if (_hsState == HS_BUFFER_HOUSE && T(iTBT) < TMin(iTBT) - TDELTA) {
        setHsState(HS_PAUSED); // switch off heating from the water buffer
      }
      if (_hsState != HS_WOOD_HOUSE && _hsState != HS_BUFFER_HOUSE) {
        setHsState(HS_GAS_HOUSE); // heating from the gas furnace
      }
    } else {
      // hysteresis: start above WF_MIN_TEMP, stop only below WF_MIN_TEMP - TDELTA
      float twfMin = _hsState == HS_WOOD_BUFFER ? WF_MIN_TEMP - TDELTA : WF_MIN_TEMP;
      if (T(iTWF) > twfMin && T(iTWF) >= T(iTBB)) {
        // heating the water buffer from the wood furnace while it's temperature
        // is greater than the water buffer's temperature measured at the bottom (or middle)
        setHsState(HS_WOOD_BUFFER);
      } else {
        // kind of switch off
        setHsState(HS_PAUSED); // keep taps position, but stop water pumps and gas furnace
      }
    }
  } else { // manual command mode, nothing allowed yet
    if (_hsState == HS_WOOD_HOUSE && T(iTWF) < TMin(iTWF)) {
      setHsState(HS_PAUSED);
    } else
    if (_hsState == HS_BUFFER_HOUSE && T(iTBT) < TMin(iTBT)) {
      setHsState(HS_PAUSED);
    } else
    if (_hsState == HS_WOOD_BUFFER) {
      if (T(iTWF) < WF_MIN_TEMP - TDELTA || T(iTWF) < T(iTBB)) {
        setHsState(HS_PAUSED);
      }
    }
  }

//   detectError();
}
