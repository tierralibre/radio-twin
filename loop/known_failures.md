<!-- SPDX-License-Identifier: MIT -->

# Tests of RadioFoundry's hardware suite that fail on the twin, and why

`known_failures.txt` is what `gates.py` reads; this file gives the reasons. An entry leaves the list when its
cause is fixed. A failure that is not listed turns gate G3 red.

| Test | Reason | Fixed by |
|---|---|---|
| `test_p25.py::test_p25_channel_switch` | The modem block is not modeled: nothing is ever received | The modem model (SPEC.md 13) |
| `test_split_duplex.py::test_split_align` | The modem's slot clock is not modeled | The modem model |
| `test_cps.py::test_cps_write_restore` | Not confirmed. The write, the byte-for-byte read-back and the restore all pass (16 KB over the vendor protocol, no byte lost); the radio does not show the renamed channel within 3 s. The twin's radio has never stored a codeplug: it shows the firmware's built-in channels, and after the write its storage view reads `codeplug.source=builtin`, `codeplug.evidence=0,0`. The test writes only the sectors its edit changed, so the stored area holds no channel that passes the firmware's checks, and the firmware keeps the built-in set (codeplug-native.md). Most likely the test assumes a radio that already stores a codeplug, as every real test radio does. To confirm: store a codeplug on the twin first, then run the test | Confirm, then report to the project or give the twin a stored codeplug |

## Fixed, and no longer listed

| Test | What it waited for | Since |
|---|---|---|
| `test_radio_features.py::test_beep_counts` | The audio path: the modem's microphone interrupt paces the firmware's audio stream, and the prompt FIFO plays it | 2026-12-19, the audio model (`twin/tools/audio_check.py`) |
