# AI-Based Smart Industrial Vibration Sensor Node

An ESP32 node that sits on a small motor, reads its vibration, temperature and shaft speed, and decides on the chip whether the machine is idle, normal or unbalanced. No cloud and no internet. The node makes its own WiFi network and shows the result on an OLED, an LED, a buzzer and a web page.

Course project for Electronic Product Development (Sessional), School of Electronics Engineering, KIIT. A demonstration video is in `demo/`.

## How it works

1. The MPU-6050 is read about 1000 times a second in windows of 128 samples (roughly 0.1 s).
2. Eight features are calculated per window: RMS on X, Y and Z, total RMS, peak, crest factor, kurtosis and a zero-crossing frequency estimate.
3. A Random Forest (8 trees, depth 6) trained on our own data classifies the window as idle, normal or imbalance. The model is exported as a C header and runs on the ESP32.
4. A majority vote over the last 5 windows is used so the output does not flicker.
5. An LM35 temperature rule runs on top of the model. Above the limit the state becomes Overheating.
6. An IR sensor counts a mark on the shaft once per turn and gives the RPM.

The sketch runs on FreeRTOS. Sampling, feature extraction, inference and the OLED run in `loop()` on core 1. The web server and the alarm each have their own task on core 0, with a mutex around the shared readings.

## Hardware

| Part | Connection |
|---|---|
| ESP32 Dev Module | USB, 5 V |
| MPU-6050 (GY-521) | SDA GPIO 25, SCL GPIO 26, 3V3, GND, AD0 to GND |
| SSD1306 OLED 128x64 | SDA GPIO 25, SCL GPIO 26, 3V3, GND |
| LM35 | Vout GPIO 34, +Vs to 5 V, GND |
| IR obstacle sensor module | OUT GPIO 14, VCC to 3V3, GND |
| Alarm LED | GPIO 27 through 220 ohm, to GND |
| Active buzzer | GPIO 33 to GND |

The MPU-6050 and the OLED share the same two I2C wires. Power the IR module from 3V3 so its output stays at 3.3 V.

The MPU-6050 has to be fixed firmly to the machine. A loose sensor gives bad readings.

## Repository layout

```text
firmware/
  final_ai_node/            main ESP32 sketch (final_ai_node.ino) and model.h
training/                   data logging and model training
  collect.py                saves labelled CSV files over serial
  train_model.py            trains the Random Forest and writes model.h
  model.h                   the trained model (included in final_ai_node/)
  confusion_matrix.png      result of the last training run
  train_random_forest_model.pdf   training output and notes
  data/                     recorded CSV files, one per condition
docs/
  Design_document revised (1).pdf
  quickstartguide_grp2.pdf
  Usermanual_grp2.pdf
  product_catalog/
  finalreport/
  Product_test_report/
images/                     photos: prototype front and side views, sensor mounting,
                            IR module, dashboard, hotspot connection, serial monitor
demo/
  PRODUCT_DEMONSTRATION.mp4
```

## Build and flash

1. Install the Arduino IDE and the ESP32 board package.
2. Install the libraries Adafruit SSD1306 and Adafruit GFX.
3. Select the board ESP32 Dev Module.
4. Open `firmware/final_ai_node/final_ai_node.ino` (ensure `model.h` is in the same folder), then upload.

The model in `model.h` is trained on one machine and one sensor position. Use your own data (below) if you mount it somewhere else.

## Collect data and train

1. Close the Arduino Serial Monitor, then run `collect.py` one condition at a time to log serial feature data:

```bash
pip install pyserial
python collect.py COM7 idle 90
python collect.py COM7 normal 90
python collect.py COM7 imbalance 90
```

Start the machine during the 5 second countdown. Record each condition twice if you can. The training script tests on the latest recording of each class, which gives a fairer accuracy than a random split. With only one recording per class it falls back to a random split, and the accuracy then looks better than it really is.

2. Open `train_model.py` in Google Colab, run it, and upload the CSV files when asked. It prints the accuracy and a confusion matrix, compares the result with a fixed-threshold rule, and downloads `model.h`.

For the frother test, imbalance was made by wrapping a wire on one side of the whisk, and the sensor was taped to the body of the frother.

## Using it

1. Power the node over USB.
2. Join the WiFi `Industrial-Sensor-G2`, password `12345678`.
3. Open `http://192.168.4.1` in a browser. The raw readings are also available as JSON at `/telemetry`.

| State | LED | Buzzer |
|---|---|---|
| Idle, Normal | off | off |
| Imbalance | on | one short beep per second |
| Overheating | on | fast continuous beeping |

The overheating limit is `OVERHEAT_C` at the top of the sketch.

The OLED shows the state, AI confidence, health score, X/Y/Z, vibration RMS, RPM and temperature.

## Results

The accuracy and confusion matrix from the last training run are in `training/confusion_matrix.png` and `training/train_random_forest_model.pdf`.

There is one recording per condition, so the test windows come from a random split of the same recordings. That makes the accuracy optimistic. A fairer test needs a second recording of each condition that is kept out of training.

The inference time per window is shown on the web page.

## Limitations

- Trained on one small machine (a coffee frother) and one sensor position. A different machine needs new data.
- Three classes only. We could not get a repeatable looseness fault on the frother, so it is not trained or verified.
- The RPM is counted over 0.5 s, so each pulse adds 120 RPM. Readings are coarse at low speed.
- The web page uses plain HTTP and the WiFi password is the default one. Change it before using the node anywhere shared.
- No EMC, environmental or safety testing was done. It is a prototype, not a safety device.

## Team

| Name | Roll no. |
|---|---|
| Shoveet Kumar Behera(LEAD) | 2430122 |
| Rohit Mishra | 2430184 |
| Ali Mohammad Imam | 2430077 |
| Siddharth Patel | 2430126 |

Faculty guide: Dr. Deepak Kumar Rout
