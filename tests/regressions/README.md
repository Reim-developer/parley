# Regression tests

One file per bug, named `NNN_Description.cxx` with
per-repository sequential numbering (next = max + 1). Each
file opens with a header comment naming the bug, the
failing behavior, and the fix. A regression case must fail
on the unfixed code and pass with the fix; verify the teeth
by reverting the fix before landing the case.

All cases aggregate into the single `parley_regressions`
test target. The directory is globbed at configure time, so
adding a case needs only the new file.

Next regression number: 005.
