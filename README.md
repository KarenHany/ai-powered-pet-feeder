# AI-Powered Pet Feeder

An intelligent IoT-based automated pet feeding system that combines ESP32 microcontrollers, computer vision, and real-time monitoring to verify pet presence and feeding behavior.

The system uses YOLOv8 object detection, RFID verification, ultrasonic sensing, and a FastAPI dashboard to create a smart closed-loop feeding platform.

---

## Features

- Automated scheduled feeding
- ESP32 + ESP32-CAM architecture
- YOLOv8 pet detection
- RFID-based pet verification
- Ultrasonic motion sensing
- Real-time FastAPI dashboard
- Live camera stream
- Feeding behavior monitoring
- Buzzer alerts for missed feeding
- Manual override controls
- Real-time event logging

---

## System Architecture

The project consists of three connected components:

### 1. Main ESP32
Handles:
- Servo motor control
- RFID verification
- Ultrasonic sensing
- LCD display
- Feeding state machine
- Wi-Fi communication

### 2. ESP32-CAM
Handles:
- Image capture
- MJPEG live streaming
- Sending images to AI server

### 3. Python AI Server
Handles:
- YOLOv8 inference
- Pet detection
- Dashboard hosting
- Event logging
- Feeding verification

---

## Technologies Used

- Python
- FastAPI
- YOLOv8
- OpenCV
- ESP32
- ESP32-CAM
- Arduino C++
- RFID (RC522)
- Ultrasonic Sensors
- IoT Systems

---

## Hardware Components

- ESP32 Dev Board
- ESP32-CAM
- RFID RC522
- HC-SR04 Ultrasonic Sensor
- SG90 Servo Motor
- DS3231 RTC
- 16x2 LCD
- Active Buzzer

---

## Screenshots

### Hardware Prototype

![Hardware](screenshots/hardware.jpg)

### Monitoring Dashboard

![Dashboard](screenshots/dashboard.jpg)

---

## Project Structure

```plaintext
backend/
esp32-main/
esp32-cam/
documentation/
screenshots/
```

---

## How It Works

1. Scheduled feeding is triggered.
2. Ultrasonic sensor detects pet presence.
3. RFID verifies pet identity.
4. ESP32-CAM captures image.
5. Python server runs YOLOv8 detection.
6. Feeding is verified and monitored.
7. Dashboard updates in real time.

---

## Installation

Install dependencies:

```bash
pip install -r requirements.txt
```

Run AI server:

```bash
python backend/ai_server.py
```

Open dashboard:

```text
http://localhost:8000/dashboard
```

---

## Future Improvements

- Mobile application
- Cloud deployment
- Multiple pet profiles
- Custom-trained eating behavior model
- Push notifications
- Feeding analytics

---

## Authors

- Karen Hany
- Arwa Ahmed
- Karim Sherif