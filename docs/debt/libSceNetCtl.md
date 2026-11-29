# libSceNetCtl — NID debt tracker

Maintained by `tools/gen_stubs.py`; format and workflow: [README.md](README.md).
Claim one line at a time (`— claimed: <agent-id>`), mark `[x]` once implemented and tested.

## Functions

<!-- progress: 7/13 -->

- [x] `sceNetCtlCheckCallback` `iQw3iQPhvUQ` — noop: the connection state never changes (always disconnected), so no event is ever pending
- [ ] `sceNetCtlCheckCallbackForNpToolkit` `u5oqtlIP+Fw`
- [ ] `sceNetCtlGetIfStat` `teuK4QnJTGg`
- [x] `sceNetCtlGetInfo` `obuxdTiwkF8`
- [ ] `sceNetCtlGetNatInfo` `JO4yuTuMoKI` — claimed: gow-libs-14c234
- [ ] `sceNetCtlGetResult` `0cBgduPRR+M`
- [x] `sceNetCtlGetState` `uBPlr0lbuiI`
- [x] `sceNetCtlInit` `gky0+oaNM4k`
- [x] `sceNetCtlRegisterCallback` `UJ+Z7Q+4ck0`
- [ ] `sceNetCtlRegisterCallbackForNpToolkit` `wIsKy+TfeLs`
- [x] `sceNetCtlTerm` `Z4wwCFiBELQ`
- [x] `sceNetCtlUnregisterCallback` `Rqm2OnZMCz0`
- [ ] `sceNetCtlUnregisterCallbackForNpToolkit` `2oUqKR5odGc`
