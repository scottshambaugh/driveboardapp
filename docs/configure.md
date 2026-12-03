
DriveboardApp Configuration
===========================

The user configuration file is `config.json` and is located in the DriveboardApp *config* directory. This directory is printed to the console when starting-up the app. It is used to build the *conf* dictionary which gets used in both the *backend* and *frontend*.

How to change
-------------
You can simply edit this file to configure the app. Alternatively you can also set configuration entries through the web interface by using a special url.

 - For example, setting the serial port to `COM3` can be achieved by calling `http://127.0.0.1:4444/confserial/COM3`
 - Setting the grid spacing to one inch call `http://127.0.0.1:4444/config/grid_mm/25.4`

To reset any entry to the default do something like this:

 - `http://127.0.0.1:4444/config/grid_mm/_default_`

 To list the configuration call:

 - `http://127.0.0.1:4444/config`

 Note: Not all entries are user-configurable through this config file.

 Setting entries through a url typed into the browser is refused while `require_xhr_header` is on (see below). Edit `config.json` instead, or turn it off first.


Safety settings
---------------
 - `require_homing` (default `true`): a job is refused until the machine has been homed since the app connected to it. A controller that restarts mid-session, or a lost connection, needs a fresh homing too. `home_on_startup` stays off by default, so the head never moves on its own at startup. Press the homing button instead.
 - `pause_on_interlock` (default `true`): when the door opens or the chiller stops during a job, the job is paused where it is. The controller only switches the beam off on its own and keeps moving, so without the pause the rest of the job would run unburnt. Resuming is refused until the interlock clears, and the UI warns that part of the job may have run with the beam off until the next job starts. Jobs are refused while the door is open or the chiller is off, whatever this is set to.
 - `require_xhr_header` (default `true`): requests that change anything (run, move, pulse, flash, reset, config writes and the like) must carry the `X-Requested-With: XMLHttpRequest` header the UI sends. Another web page open in the same browser could otherwise make it run a job or fire the laser, using the stored login. Reading status, listings and the UI itself needs no header, and neither does `/stop`. Turn this off only to use action urls by hand.


Login, network and hardware
---------------------------
 These are read from `config.json` only, and take effect on restart.

 - `users`: the login the server asks for, as `{"name": "password"}`. The default is `{"laser": "laser"}`. The UI in `frontend/request.js` sends `laser:laser`, so it needs changing to match.
 - `network_host`: the address the server listens on. The default `""` listens on every network interface. Set `"127.0.0.1"` to accept connections from this computer only.
 - `serial_port`: the port the controller is on, eg `"COM3"` or `"/dev/ttyACM0"`. The default `""` picks it automatically.
 - `firmware`: the firmware variant this machine runs, eg `"driveboardusbgecko"`, matching a `firmware/firmware.<name>.hex`. The default is guessed from the computer the app runs on: `driveboard1403` on a BeagleBone or Raspberry Pi, `driveboardusb` otherwise. 'Flash Firmware' flashes this variant, and the variant sets the interlock and limit switch polarities and the homing direction, so a machine that is not the default has to name its own here. The app refuses to start on a name with no matching hex.

 The app warns at startup when the default login is in use on a server that listens beyond this computer.



Firmware Configuration
----------------------
Custom firmwares can be created by adding special `config.xxxx.h` files in the `firmware/src` directory. For example `config.driveboardusb.h` is the configuration file for the Driveboard Element. When you click 'Rebuild Firmware' the backend will then build one firmware for every config file in the `src` directory.

To flash a custom firmware open `/flash/xxxx` with your browser. Alternatively you can make this custom firmware the default by setting `"firmware": "xxxx"` in `config.json` (see above). Then a click on 'Flash Firmware' will use it from now on.
