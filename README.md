# Build Rush

Build Rush is a phone-controlled construction maze game. The ESP32 hosts the website and creates its own Wi-Fi network. A phone on that network can control the truck and run the game without internet access or a separate server.

## Run the simulator on your computer

From the project folder, run `python buildrush.py`. Open the player page at <http://127.0.0.1:8000/> and the separate admin page at <http://127.0.0.1:8000/admin>. Create an admin username and password on the first visit. The simulator saves its own account and exercises the game flow without moving the truck.

## Upload to the truck

1. Open `firmware/BuildRush/BuildRush.ino` in Arduino IDE. The website bundle is already included next to the sketch.
2. Select the board that matches your ESP32 and the USB serial port. The sketch was built with Arduino-ESP32 core 3.3.12 for **ESP32 Dev Module** and uses the `ledcAttach` and `ledcWrite` APIs from core 3.x. `WiFi` and `WebServer` come with that board package.
3. Lift the drive wheels clear of the ground for the first run, then upload the sketch.
4. Join the open **BuildRush-Car** Wi-Fi, then scan [the player QR card](BuildRush-Play-QR.png). If the device still prompts for the old password, forget the saved network and join again. If the phone reports no internet, choose to stay connected. Open <http://192.168.4.1/> in Chrome or your regular browser before registering so the camera is available after the round. The top bar should say **Truck connected**.
5. Keep the drive wheels raised. Register with a name and Student Number, then approve the registration from the admin page. Choose **Practice** and press **Start**. Hold each direction and release it. Test **Stop** and disconnect the phone's Wi-Fi while holding a direction to check the watchdog.

The sketch preserves the motor pins you supplied for the TB6612. Check the wiring against the motor-test sketch. Change `INVERT_LEFT` or `INVERT_RIGHT` in the firmware if a side spins backward when you press Forward. `DRIVE_SPEED` and `TURN_SPEED` adjust the PWM duty.

| TB6612 | ESP32 GPIO |
|---|---:|
| PWMA / AIN1 / AIN2 | 25 / 26 / 27 |
| PWMB / BIN1 / BIN2 | 14 / 12 / 13 |
| STBY | 33 |

## Game rules in this build

- **Practice** is a one-time trial and defaults to 20 seconds. Tap **Done** to choose **Classic** or **Challenge** under the same approval. Both scored modes start after a **3, 2, 1, GO** countdown, default to 1 minute, and can end early. Open **Round timers** in the admin panel to set each duration in seconds for future rounds. Restarting the truck restores the defaults.
- The inventory is 10 Sand blocks at 20 points each, 15 Rock blocks at 50 points each, and 10 Brick blocks at 70 points each. Classic counts delivered blocks and caps the final score at 1,600. The draft minimums for Class C, B, and A are 100, 200, and 300 points. Challenge checks the exact required count of each block type and reveals the prize result on a match.
- The controller uses a single active round. The truck is set to stop if it goes about 350 ms without a fresh motion command. Student numbers accept letters, digits, and hyphens between groups and preserve leading zeros. Enter one before each round.
- After Classic or Challenge, tap **Evaluate**, then choose the camera shutter or **Gallery**. Confirm the permission choice to open the camera or select one photo. On the truck's local HTTP page, the phone opens its native camera or photo picker and provides its available camera controls. Review the photo before you tap **Submit for scoring**.
- If the Wi-Fi sign-in window does not open the camera, tap **Continue in browser**, then **Copy link**. Stay connected to `BuildRush-Car` and paste the link into Chrome or your regular browser on the same phone. It opens the photo step for the same round without a second registration.
- The scoring worker counts Sand, Rock and Brick from the submitted photo. The admin can monitor the photo and scoring status. Scoring remains pending until a trained worker is running. Use **Return to queue** to release a turn without generating a score.
- The ESP32 calculates the score or matches the target, then sends the result to the player. The round record includes the Student Number, mode, outcome, and any applicable counts, score, or prize.

## Player queue and booth admin

Players read the **Data Privacy Notice** before registering with their **Full Name** and **Student Number**. Names accept Latin letters, including Ñ and accented letters, spaces, hyphens, apostrophes, and periods for initials. Student Numbers accept digits only and retain leading zeros. Registration saves the accepted notice version and the timestamp from the player's device. Keep the registration tab open while waiting. After approval, the player chooses a mode and presses **Start**. In Classic and Challenge, the player sees the pre-start countdown, then both screens show the round timer.

Rankings are available to booth admins through **Sort by Classic score**. Keep admin credentials and identifiable downloads with the authorized booth team. The ESP32 site uses local HTTP, and its application data files are stored in LittleFS. Treat the truck, the Wi-Fi credentials, and the booth laptop as part of the privacy boundary.

Players can ask the lead organizer at the registration desk to access, correct, or request deletion of their data. The signed-in admin can use **Delete data** for one registration or **Delete all player data** for the exhibit. Finish or release the current turn before deleting. The team should use the bulk control within 30 days after prize distribution, or after the exhibit if there are no prizes. Apply the same schedule separately to files downloaded to the laptop, imported databases, and backups. Use a separate simulator database for any demo with real participants so retention applies to that event's records only.

## Start photo scoring

Connect the laptop to **BuildRush-Car** and run the scoring worker from the project folder. On the booth laptop, use the Python environment already set up for scoring:

```powershell
& "$env:LOCALAPPDATA\BuildRushVision\venv\Scripts\python.exe" .\vision_worker.py --username YOUR_ADMIN_USERNAME
```

Enter the admin password when prompted. Keep the terminal open while players submit finish photos. On another laptop, install `ultralytics`, `onnxruntime`, and `Pillow` before going offline and run `python vision_worker.py --username YOUR_ADMIN_USERNAME` using that environment.

The default scorer uses `models/buildrush-blocks-finish-zone.onnx` for photos with long green tape edges and `models/buildrush-blocks-booth.onnx` for other photos. Restart the scoring worker after updating the model files. Pass `--model path/to/detector.onnx` to use a custom ONNX detector with the labels `sand`, `rock`, and `brick`. The worker signs in with the existing admin account and uses a separate scoring session. It counts blocks on the laptop. The ESP32 applies the game rules and makes the saved result available to both the player and admin pages. The submitted image is kept in memory and discarded on scoring, retake, release, or after 10 minutes. Fill the image with the finish zone, or calibrate `--roi LEFT TOP RIGHT BOTTOM` for a consistent framing guide. The worker requests a retake when it finds no blocks, unless `--allow-empty` is enabled.

The booth model matched all three counts on 10 of the 12 photos in `block-dataset/for testing` using upload-sized JPEGs. This set was used to compare detection settings. Test with new photos before relying on it at the exhibit, especially for rocks and bricks in shadow.

On a separate phone or laptop connected to **BuildRush-Car**, open <http://192.168.4.1/admin>. On the first visit, choose a username and a dedicated booth password of at least 12 characters. With the ESP32 already powered on, hold its **BOOT** button while clicking **Create account**, then release it. This limits first-time setup to someone at the truck. For later visits, sign in with the same username and password. Restarting the ESP32 ends the session and keeps the saved account.

The admin can search registrations by name or Student Number. The waiting list follows registration order and selects the first waiting player by default. Select the player and press **Call next player** to approve their turn. Record their tally before calling the next player. Use **Return to queue** if an approved player has not started or their connection expires.

The ESP32 stores registrations and completed results on flash. Registrations survive a reboot, and unfinished turns need approval again after restart. The truck Wi-Fi is configured for up to eight connected devices, including the admin device. Connecting to Wi-Fi does not grant control of the truck. Only one approved player can start a round.

After a device switches Wi-Fi or disconnects, rejoin **BuildRush-Car**, then reload the player or admin page. The firmware uses the same addresses and player QR after reconnecting. Sign in again if the ESP32 restarted. Keep the laptop on **BuildRush-Car** while it runs the scoring worker.

## Retrieve scored rounds

On the admin page, choose **Download scores** between rounds to get `buildrush-records.jsonl`. This file contains round results keyed by Student Number. The admin's **Registrations** view also shows names and players without a completed round.

To add the download to the SQLite database on your PC, run the following from the project folder. Importing the same download again skips rounds already in the database.

```powershell
python buildrush.py --import-records "$env:USERPROFILE/Downloads/buildrush-records.jsonl"
```

On Windows, the booth database is `%LOCALAPPDATA%\BuildRush\records.sqlite3`. The computer simulator saves to `simulation.sqlite3` in the same folder. Use `--db` to specify another location. To look up one student's history in the booth database, export it to a new file by number.

```powershell
python buildrush.py --export-records student-rounds.jsonl --student-number 2024-00123
```

Keep downloads and the database with the booth team because they contain student numbers. Back up the truck's records before erasing its flash or changing the Arduino partition scheme.

## Edit the website

Edit `web/index.html`, `web/styles.css`, or `web/app.js`. Classic points and thresholds and the Challenge target counts live in `game_rules.json`. Counts follow Sand, Rock, Brick order. To put your changes on the ESP32, run `python buildrush.py --bundle` and upload the sketch again. The simulator uses the website source directly.
