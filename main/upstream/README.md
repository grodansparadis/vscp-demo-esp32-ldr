# Upstream VSCP Level II firmware

The MIT-licensed sources retain their original copyright and license notices.
They come from [grodansparadis/vscp-firmware](https://github.com/grodansparadis/vscp-firmware/tree/2f100c2b75420d8d949546f2152eb15c4672c7da)
at commit `2f100c2b75420d8d949546f2152eb15c4672c7da`. The two project and compiler headers come from the Arduino port at the same commit.

Local change in `vscp-firmware-level2.c`: return the fixed 32-byte MDF URL field in the Level II Who Is There reply. Copy the field by length, since a full field need not contain a terminator. This preserves the node's 48-byte discovery reply.

Local change in `vscp-firmware-helper.c`: compare the nonnegative data offset as `size_t` so it builds under strict host compiler warnings.
