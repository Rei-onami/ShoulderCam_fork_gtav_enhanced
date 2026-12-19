# ShoulderCam_fork_gtav_enhanced
<b>The original mod was created by <u>CamxxCore</u> - all credit goes to him.</b>

<h1>Mod now works with Enhanced version (v1.0.1158.16) from Steam</h1>

Functionality on other versions is not guaranteed.
I cannot check other versions

The original mod <a href="https://www.gta5-mods.com/scripts/shoulder-swap-camera">shoulder-swap-camera</a> is no longer being updated, but since the author made the 
<a href="https://github.com/CamxxCore/ShoulderCam">source code</a> open, I have updated it.
This script adds the ability to switch shoulders (camera side) while aiming.

- Fixed an issue with switching camera shoulders while using shotguns.
- Added a customizable activation key (for both gamepads and keyboards).
- Added [Cache] saving in ini to speed up the process of locating the camera address in the game's memory.
- Added a logging feature - please enable it if you encounter any issues and share the log file in the comments.

<h1>Known bugs:</h1>

- When releasing aim button and character is moving in certain directions, the camera may skip a couple of frames
- The camera may skip a couple of frames when releasing aim button if the distance or height (ForwardOffset= and VerticalOffset= ) of the camera has been modified.

- When using a gamepad, the mod disables the default in-game function of the button (assigned to camera toggling Control= in the .ini file) upon the first press while aiming.
If you press the gamepad activation key simultaneously with another button(except for sticks or shooting) for the first time, that button's function might also be accidentally blocked. To fix this, delete the following lines from the .ini file:
PadControl=173
PadBlock=19,20,43,48,187,233,309,311
Then, restart the game.

v0.12
Initial release