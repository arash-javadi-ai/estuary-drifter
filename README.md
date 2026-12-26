# Estuary Drifter

A simulated ESP32 node that watches estuary water for unusual change and possible plankton blooms, and shows it on a live web dashboard.

**Run it:** https://wokwi.com/projects/484477194155991041

> This is a simulation, made in December 2026 with AI help. It has never been in water and is not validated.

## The idea
Estuaries change quickly: storms bring fresh, muddy water, and plankton can bloom afterwards. A low-cost node left in the water could learn what "normal" looks like, raise a flag when it changes, and keep its data safe when the connection drops. This project explores that idea in the Wokwi simulator.

## How it works
```
sensors -> ESP32 (filter, learn, classify) -> Wi-Fi -> MQTT broker -> dashboard.html
```
1. Once a second the ESP32 reads the sensors. Each analogue reading is the median of five.
2. For the first 10 readings it learns the normal chlorophyll, temperature, turbidity and salinity.
3. It scores each new reading by its distance from the running mean, in standard deviations (`z`).
4. It learns only from ordinary water, so an event does not become the new normal.
5. It sends data every 2 s in quiet water and every 1 s while learning or alerting (simulated time).
6. If the link is down it keeps up to 120 readings and sends them later, oldest first.

| State | Meaning | Ring colour |
|---|---|---|
| `LEARNING` | Building the baseline | Grey |
| `NORMAL` | Nothing unusual | Blue |
| `WATCH` | Unusual change (`z` above 3) | Amber |
| `BLOOM?` | Chlorophyll far above normal (`z` above 4) in enough light | Green |
| `FAULT` | A sensor is lost or at its limit | Purple |

## Components
| Part | Pin | Role |
|---|---|---|
| ESP32 DevKit | - | Controller and Wi-Fi |
| DS18B20 + 4.7 kΩ resistor | 4 | Water temperature |
| Photoresistor module | 34 | Light |
| Potentiometer 1 | 35 | Stands in for a turbidity sensor |
| Potentiometer 2 | 32 | Stands in for a salinity sensor |
| Potentiometer 3 | 33 | Stands in for a chlorophyll sensor |
| SSD1306 OLED | 21, 22 | State, values, chlorophyll trace, plankton animation |
| 16-LED ring | 13 | State colour |
| Green and red LEDs + 220 Ω | 25, 26 | No alert / alert |
| Buzzer | 27 | Sounds during `BLOOM?` |
| Blue button | 14 | Cuts and restores the link |
| Red button | 12 | Story mode on/off |

## Try it
Press play. **Story mode** runs a 50-second loop of simulated time: calm water, a storm (`WATCH`), calm, then a bloom (`BLOOM?`). The simulator can run much slower than real time, so allow several minutes.

Manual tests (wait for `NORMAL`, press the red button, hold buttons for about a second):

| Action | Expected |
|---|---|
| Turn potentiometer 3 up | `BLOOM?` and buzzer |
| Change potentiometer 2 a lot | `WATCH` |
| Turn potentiometer 1 to maximum | `FAULT` |
| Press the blue button | Screen shows `OFF`, queued count rises |
| Press it again | `LIVE`, queue empties |

The story sequence and the dashboard connection have been run. The manual tests are expectations from the code and have not all been checked.

## Dashboard
**Live dashboard:** https://arash-javadi-ai.github.io/estuary-drifter/dashboard.html

Open it while the simulation is running, and keep the Wokwi window visible (a hidden tab pauses the simulation). The page shows the connection path, the age of the last message, a state history and the raw messages. The broker keeps the newest live reading, so a newly opened page shows it at once, marked as saved. The ESP32 publishes to the public broker `broker.hivemq.com` on topic `estuary-drifter-demo-7f3a9c/node1/data`, and the page subscribes over secure WebSocket.

The broker is public: anyone who knows the topic can read or publish to it, and two running copies will mix their readings. The page keeps no history after reload.

## Files
| File | Content |
|---|---|
| `sketch.ino` | Firmware |
| `diagram.json` | Wokwi wiring and layout |
| `libraries.txt` | Arduino libraries |
| `dashboard.html` | Live dashboard |

## Limitations
- Three of the sensors are knobs, not real probes; no calibration.
- Position is an invented drift path, not GPS.
- Anomaly detection is simple statistics, not a trained AI model.
- No power budget, waterproofing or biofouling handling.

## Next steps
1. Build one physical unit with real temperature, light and turbidity sensors.
2. Calibrate against reference measurements.
3. Train a classifier on labelled data and measure its errors and uncertainty.
4. Replace the public broker with an authenticated service and store the history.
