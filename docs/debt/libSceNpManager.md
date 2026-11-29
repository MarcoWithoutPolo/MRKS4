# libSceNpManager — NID debt tracker

Maintained by `tools/gen_stubs.py`; format and workflow: [README.md](README.md).
Claim one line at a time (`— claimed: <agent-id>`), mark `[x]` once implemented and tested.

## Functions

<!-- progress: 7/49 -->

- [ ] `sceNpAbortRequest` `OzKvTvg3ZYU`
- [x] `sceNpCheckCallback` `3Zl8BePTh9Y` — noop: offline the sign-in state and game presence never change, so no callback event is ever pending
- [ ] `sceNpCheckCallbackForLib` `JELHf4xPufo`
- [ ] `sceNpCheckNpAvailability` `2rsFmlGWleQ`
- [ ] `sceNpCheckNpAvailabilityA` `8Z2Jc5GvGDI`
- [ ] `sceNpCheckPlus` `r6MyYJkryz8`
- [ ] `sceNpCreateAsyncRequest` `eiqMCt9UshI`
- [ ] `sceNpCreateRequest` `GpLQDNKICac`
- [ ] `sceNpDeleteRequest` `S7QTn72PrDw`
- [ ] `sceNpGetAccountCountry` `Ghz9iWDUtC4`
- [ ] `sceNpGetAccountCountryA` `JT+t00a3TxA`
- [ ] `sceNpGetAccountDateOfBirth` `8VBTeRf1ZwI`
- [ ] `sceNpGetAccountDateOfBirthA` `q3M7XzBKC3s`
- [ ] `sceNpGetAccountId` `a8R9-75u4iM`
- [ ] `sceNpGetAccountIdA` `rbknaUjpqWo`
- [ ] `sceNpGetAccountLanguage` `KZ1Mj9yEGYc`
- [ ] `sceNpGetAccountLanguageA` `TPMbgIxvog0`
- [ ] `sceNpGetGamePresenceStatus` `IPb1hd1wAGc`
- [ ] `sceNpGetGamePresenceStatusA` `oPO9U42YpgI`
- [ ] `sceNpGetNpId` `p-o74CnoNzY`
- [x] `sceNpGetOnlineId` `XDncXQIJUSk`
- [ ] `sceNpGetParentalControlInfo` `ilwLM4zOmu4`
- [x] `sceNpGetState` `eQH7nWPcAgc`
- [ ] `sceNpGetUserIdByAccountId` `VgYczPGB5ss`
- [ ] `sceNpInGameMessageAbortHandle` `BdykpTwq2bs`
- [ ] `sceNpInGameMessageCreateHandle` `s4UEa5iBJdc`
- [ ] `sceNpInGameMessageDeleteHandle` `+anuSx2avHQ`
- [ ] `sceNpInGameMessageGetMemoryPoolStatistics` `Ubv+fP58W1U`
- [ ] `sceNpInGameMessageInitialize` `GFhVUpRmbHE`
- [ ] `sceNpInGameMessagePrepare` `Vh1bhUG6mSs`
- [ ] `sceNpInGameMessagePrepareA` `IkL62FMpIpo`
- [ ] `sceNpInGameMessageSendData` `ON7Sf5XEMmI`
- [ ] `sceNpInGameMessageSendDataA` `PQDFxcnqxtw`
- [ ] `sceNpInGameMessageTerminate` `bMG3cVmUmuk`
- [ ] `sceNpNotifyPlusFeature` `Gaxrp3EWY-M`
- [ ] `sceNpPollAsync` `uqcPJLWL08M`
- [ ] `sceNpRegisterGamePresenceCallback` `uFJpaKNBAj4`
- [x] `sceNpRegisterGamePresenceCallbackA` `KswxLxk4c1Y`
- [ ] `sceNpRegisterPlusEventCallback` `GImICnh+boA`
- [ ] `sceNpRegisterStateCallback` `VfRSmPmj8Q8`
- [x] `sceNpRegisterStateCallbackA` `qQJfO8HAiaY`
- [ ] `sceNpRegisterStateCallbackForToolkit` `0c7HbXRKUt4`
- [x] `sceNpSetContentRestriction` `A2CQ3kgSopQ`
- [x] `sceNpSetNpTitleId` `Ec63y59l9tw`
- [ ] `sceNpSetTimeout` `-QglDeRr8D8`
- [ ] `sceNpUnregisterPlusEventCallback` `xViqJdDgKl0`
- [ ] `sceNpUnregisterStateCallback` `mjjTXh+NHWY`
- [ ] `sceNpUnregisterStateCallbackForToolkit` `YIvqqvJyjEc`
- [ ] `sceNpWaitAsync` `jyi5p9XWUSs`
