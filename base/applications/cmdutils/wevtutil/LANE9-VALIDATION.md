# C23 Lane 9: wevtutil sl Options - Validation Guide

## Overview
This document guides validation of the 5 new `wevtutil sl` options added in commit 95fc04a2:
- `/enabled`: Channel enabled state
- `/logfilename`: Log file path  
- `/autobackup`: Auto-backup flag
- `/isolation`: Isolation level
- `/channelaccess`: Channel access SDDL

## Validation Requirements (from Pam mu3j)

### 1. Persistence Across Service Restart (m700 VM)
Each option must persist across:
1. Service restart (new process)
2. System reboot (confirms registry persistence)

**Test Script:**
```batch
REM Set all 5 options on Application log
wevtutil sl Application /enabled:true
wevtutil sl Application /maxsize:52428800
wevtutil sl Application /logfilename:"C:\test.evtx"
wevtutil sl Application /autobackup:true
wevtutil sl Application /isolation:app

REM Capture before restart
wevtutil gl Application /l:1 > before-restart.txt

REM Restart service
net stop eventlog /y && timeout /t 2 && net start eventlog && timeout /t 2

REM Capture after restart (new process) - MUST match before-restart.txt
wevtutil gl Application /l:1 > after-restart.txt

REM PASS: All 5 options visible in after-restart.txt with same values as before-restart.txt
```

### 2. Unimplemented Options Error Matching (Win11 comparison)
The 3 unimplemented options must return same error as Win11:
- `/level` - returns ERROR_CALL_NOT_IMPLEMENTED
- `/keywords` - returns ERROR_CALL_NOT_IMPLEMENTED
- `/config` - returns ERROR_CALL_NOT_IMPLEMENTED

**Win11 Reference Needed:**
```batch
wevtutil sl Application /level:2 2>&1
wevtutil sl Application /keywords:0x1 2>&1
wevtutil sl Application /config:test 2>&1
```

Compare error messages and exit codes against Orosi output.

**PASS:** Exact text and exit code match.

## Implementation Status
- ✓ 5 options implemented in CmdSetLog (line 901-984)
- ✓ Registry persistence confirmed via Run 2 VM test (/maxsize)
- ✓ wevtutil qe /f:text verified working
- ⏳ Full persistence validation (all 5 options + reboot) pending m700 test
- ⏳ Error text validation pending Win11 reference capture

## Review Checklist
- [ ] m700 test results show all 5 options persist across restart + reboot
- [ ] Registry captures confirm persistence mechanism
- [ ] Error text for /level, /keywords, /config match Win11 exactly
- [ ] Exit codes match Win11
- [ ] CI 5/5 passes
- [ ] Ready for Ryan landing
