# libSceNpManager — NID debt tracker

Maintained by `tools/gen_stubs.py`; format and workflow: [README.md](README.md).
Claim one line at a time (`— claimed: <agent-id>`), mark `[x]` once implemented and tested.

## Functions

<!-- progress: 40/49 -->

- [x] `sceNpAbortRequest` `OzKvTvg3ZYU`
- [x] `sceNpCheckCallback` `3Zl8BePTh9Y` — noop: offline the sign-in state and game presence never change, so no callback event is ever pending
- [x] `sceNpCheckCallbackForLib` `JELHf4xPufo` — noop: offline the NP libraries' state never changes, so no library callback event is ever pending
- [x] `sceNpCheckNpAvailability` `2rsFmlGWleQ`
- [x] `sceNpCheckNpAvailabilityA` `8Z2Jc5GvGDI`
- [x] `sceNpCheckPlus` `r6MyYJkryz8`
- [ ] `sceNpCreateAsyncRequest` `eiqMCt9UshI`
- [x] `sceNpCreateRequest` `GpLQDNKICac`
- [x] `sceNpDeleteRequest` `S7QTn72PrDw`
- [x] `sceNpGetAccountCountry` `Ghz9iWDUtC4`
- [x] `sceNpGetAccountCountryA` `JT+t00a3TxA`
- [x] `sceNpGetAccountDateOfBirth` `8VBTeRf1ZwI`
- [x] `sceNpGetAccountDateOfBirthA` `q3M7XzBKC3s`
- [x] `sceNpGetAccountId` `a8R9-75u4iM`
- [x] `sceNpGetAccountIdA` `rbknaUjpqWo`
- [x] `sceNpGetAccountLanguage` `KZ1Mj9yEGYc`
- [x] `sceNpGetAccountLanguageA` `TPMbgIxvog0`
- [x] `sceNpGetGamePresenceStatus` `IPb1hd1wAGc`
- [x] `sceNpGetGamePresenceStatusA` `oPO9U42YpgI`
- [x] `sceNpGetNpId` `p-o74CnoNzY`
- [x] `sceNpGetOnlineId` `XDncXQIJUSk`
- [ ] `sceNpGetParentalControlInfo` `ilwLM4zOmu4`
- [x] `sceNpGetState` `eQH7nWPcAgc`
- [x] `sceNpGetUserIdByAccountId` `VgYczPGB5ss`
- [x] `sceNpInGameMessageAbortHandle` `BdykpTwq2bs`
- [x] `sceNpInGameMessageCreateHandle` `s4UEa5iBJdc`
- [x] `sceNpInGameMessageDeleteHandle` `+anuSx2avHQ`
- [x] `sceNpInGameMessageGetMemoryPoolStatistics` `Ubv+fP58W1U`
- [x] `sceNpInGameMessageInitialize` `GFhVUpRmbHE`
- [ ] `sceNpInGameMessagePrepare` `Vh1bhUG6mSs`
- [x] `sceNpInGameMessagePrepareA` `IkL62FMpIpo`
- [ ] `sceNpInGameMessageSendData` `ON7Sf5XEMmI`
- [x] `sceNpInGameMessageSendDataA` `PQDFxcnqxtw`
- [x] `sceNpInGameMessageTerminate` `bMG3cVmUmuk`
- [ ] `sceNpNotifyPlusFeature` `Gaxrp3EWY-M`
- [ ] `sceNpPollAsync` `uqcPJLWL08M`
- [x] `sceNpRegisterGamePresenceCallback` `uFJpaKNBAj4`
- [x] `sceNpRegisterGamePresenceCallbackA` `KswxLxk4c1Y`
- [ ] `sceNpRegisterPlusEventCallback` `GImICnh+boA`
- [x] `sceNpRegisterStateCallback` `VfRSmPmj8Q8`
- [x] `sceNpRegisterStateCallbackA` `qQJfO8HAiaY`
- [x] `sceNpRegisterStateCallbackForToolkit` `0c7HbXRKUt4`
- [x] `sceNpSetContentRestriction` `A2CQ3kgSopQ`
- [x] `sceNpSetNpTitleId` `Ec63y59l9tw`
- [x] `sceNpSetTimeout` `-QglDeRr8D8`
- [ ] `sceNpUnregisterPlusEventCallback` `xViqJdDgKl0`
- [x] `sceNpUnregisterStateCallback` `mjjTXh+NHWY`
- [x] `sceNpUnregisterStateCallbackForToolkit` `YIvqqvJyjEc`
- [ ] `sceNpWaitAsync` `jyi5p9XWUSs`
