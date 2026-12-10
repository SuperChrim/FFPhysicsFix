FFPhysicsFix - build and install
================================

WHAT IT FIXES (each part can be switched off in FFPhysicsFix.ini)
- Breast physics speed depending on frame rate.
- Jitter of hair, skirt and bow at high frame rates.
- Wind on hair, skirt and bow being much too strong at high frame rates (30 fps = original).
- The big breast bounce when a character first appears or snaps to a new place (much worse at
  240 fps). Strength is set by BreastSpawnCap in the ini (default 1.3; original game = 2.5).
The log (FFPhysicsFix.log) may also contain a "Jitter table" line. That only appears if the jitter fix
had to drop a cloth entry that was still in use, so if you ever see it, please send the log.
The log (FFPhysicsFix.log) should say "installed" for each fix that is switched on.
Not covered: the cloth still steps at its own fixed 60 per second, so at 60 fps and above it
moves about twice as fast as it did at 30 fps. Skirt-through-arm clipping is also not changed.
The small hair / skirt kick at spawn or snap is also left alone: capping it also changed normal
cloth movement, so it was judged not worth it.

BUILD (GitHub, no installs needed)
1. Make a free account at github.com and create a new repository (private is fine).
2. On the repository page choose  Add file > Upload files  and upload
   FFPhysicsFix.cpp and FFPhysicsFix.ini (drag them in, then Commit).
3. Choose  Add file > Create new file.  In the name box type exactly:
       .github/workflows/build.yml
   (typing the slashes creates the folders). Paste in the contents of build.yml
   from this package and Commit.
4. Open the Actions tab. A run called "Build FFPhysicsFix" should be going (if not,
   open it from the left list and press "Run workflow"). Wait for the green tick.
5. Click the finished run, scroll to Artifacts, and download FFPhysicsFix.
   Unzip it: you get FFPhysicsFix.asi and FFPhysicsFix.ini.

INSTALL
1. Download the x64 build of "Ultimate ASI Loader" (github.com/ThirteenAG/Ultimate-ASI-Loader,
   Releases page). Rename its DLL to dinput8.dll (if that doesn't work, try version.dll
   or winmm.dll) and put it in the game folder, next to FATAL_FRAME_MOBW.exe.
2. Put FFPhysicsFix.asi and FFPhysicsFix.ini in the same folder.
3. Start the game. After it has been running a bit, FFPhysicsFix.log appears next to the
   .asi. "Hook installed" in that log means it worked.

UNINSTALL: delete the .asi (and the loader DLL if you don't use it for anything else).


FATAL FRAME: MASK OF THE LUNAR ECLIPSE (FATAL_FRAME_MOL.exe)
The same FFPhysicsFix.asi also works in this game. Build it the same way, then in the Mask game
folder put FFPhysicsFix.asi plus FFPhysicsFix_MOL.ini renamed to FFPhysicsFix.ini (and the ASI loader).
Only the breast speed fix is on there. The log (FFPhysicsFix.log) should say
"Running in Fatal Frame: Mask of the Lunar Eclipse" and "Breast fix installed".
The cloth, wind and spawn-kick fixes are off by default in that game (not checked there).
