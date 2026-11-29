# PSN (NP) on a relinked title: a console with no PSN account

Owner decision (2026-11-28): a relinked title runs on a console where the logged-in local user
has **no PSN account**. Nobody is signed in to PSN, and nothing is ever sent to Sony's servers.
The NP libraries answer the way the console would in that state:

- `sceNpGetState` reports the signed-out state (`kStateSignedOut`).
- Account queries for the local user (`sceNpGetOnlineId`, ...) fail with "not signed up". For
  any other user id they fail with "user not found".
- Online services (title user storage, ranking, matching, Web API, ...) fail with their own
  "not signed in / no login" code when a request needs PSN.

## Error codes used, and where they come from

Our `reference/` folder has no NP error codes. The values below come from the psdevwiki PS4 error
code table (https://www.psdevwiki.com/ps4/Error_Codes and
https://www.psdevwiki.com/ps4/Talk:Error_Codes). They were read from the public CSV dump of that
table in https://github.com/BenjaminFaal/ps4-error-codes
(`src/main/resources/input/psdevwiki_error_codes.csv`). Only names, values and short meanings
were taken.

| Name | Value | Meaning (from the table) | Used by |
|---|---|---|---|
| `SCE_NP_ERROR_INVALID_ARGUMENT` | `0x80550003` | invalid argument | libSceNpManager |
| `SCE_NP_ERROR_SIGNED_OUT` | `0x80550006` | signed out | (not used yet) |
| `SCE_NP_ERROR_USER_NOT_FOUND` | `0x80550007` | user not found | libSceNpManager, libSceNpTus, libSceNpScore, libSceNpAuth, libSceNpUtility, libSceNpMatching2, libSceNpWebApi |
| `SCE_NP_ERROR_NOT_SIGNED_UP` | `0x8055000A` | called in the not signed-up state | libSceNpManager, libSceNpTus, libSceNpScore, libSceNpAuth, libSceNpUtility |
| `SCE_NP_ERROR_CALLBACK_NOT_REGISTERED` | `0x80550009` | callback not registered | libSceNpManager |
| `SCE_NP_ERROR_ABORTED` | `0x80550012` | aborted | libSceNpManager |
| `SCE_NP_ERROR_REQUEST_NOT_FOUND` | `0x80550014` | request not found | libSceNpManager |
| `SCE_NP_COMMUNITY_ERROR_INVALID_ARGUMENT` | `0x80550704` | invalid argument | libSceNpScore, libSceNpTus |
| `SCE_NP_COMMUNITY_ERROR_INVALID_ID` | `0x8055070E` | invalid id | libSceNpScore, libSceNpTus |
| `SCE_NP_AUTH_ERROR_INVALID_ARGUMENT` | `0x80550301` | invalid argument | libSceNpAuth |
| `SCE_NP_AUTH_ERROR_INVALID_SIZE` | `0x80550302` | invalid size | libSceNpAuth |
| `SCE_NP_AUTH_ERROR_ABORTED` | `0x80550304` | aborted | libSceNpAuth |
| `SCE_NP_AUTH_ERROR_REQUEST_NOT_FOUND` | `0x80550306` | request not found | libSceNpAuth |
| `SCE_NP_MATCHING2_ERROR_ALREADY_INITIALIZED` | `0x80550C02` | already initialized | libSceNpMatching2 |
| `SCE_NP_MATCHING2_ERROR_NOT_INITIALIZED` | `0x80550C03` | not initialized | libSceNpMatching2 |
| `SCE_NP_MATCHING2_ERROR_CONTEXT_NOT_FOUND` | `0x80550C06` | context not found | libSceNpMatching2 |
| `SCE_NP_MATCHING2_ERROR_INVALID_ARGUMENT` | `0x80550C0A` | invalid argument | libSceNpMatching2 |
| `SCE_NP_MATCHING2_ERROR_NOT_NP_SIGN_IN` | `0x80550C2F` | not signed in to NP | libSceNpMatching2 |
| `SCE_NP_WEBAPI_ERROR_INVALID_ARGUMENT` | `0x80552902` | invalid argument | libSceNpWebApi |
| `SCE_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND` | `0x80552904` | library context not found | libSceNpWebApi |
| `SCE_NP_WEBAPI_ERROR_USER_CONTEXT_NOT_FOUND` | `0x80552905` | user context not found | libSceNpWebApi |
| `SCE_NP_WEBAPI_ERROR_REQUEST_NOT_FOUND` | `0x80552906` | request not found | libSceNpWebApi |
| `SCE_NP_WEBAPI_ERROR_NOT_SIGNED_IN` | `0x80552907` | called an API that requires the user to be signed in | libSceNpWebApi |
| `SCE_NP_WEBAPI_ERROR_PUSH_EVENT_FILTER_NOT_FOUND` | `0x8055290B` | push event filter not found | libSceNpWebApi |
| `SCE_NP_WEBAPI_ERROR_HANDLE_NOT_FOUND` | `0x8055290D` | handle not found | libSceNpWebApi |
| `SCE_NP_IN_GAME_MESSAGE_ERROR_INVALID_ARGUMENT` | `0x80552B02` | invalid argument | libSceNpManager |
| `SCE_NP_IN_GAME_MESSAGE_ERROR_LIB_CONTEXT_NOT_FOUND` | `0x80552B03` | library context not found | libSceNpManager |
| `SCE_NP_IN_GAME_MESSAGE_ERROR_NOT_SIGNED_IN` | `0x80552B04` | not signed in | libSceNpManager |
| `SCE_NP_IN_GAME_MESSAGE_ERROR_HANDLE_NOT_FOUND` | `0x80552B05` | handle not found | libSceNpManager |

| `SCE_NP_TROPHY_ERROR_INVALID_TROPHY_ID` | `0x8055160A` | invalid trophy id | libSceNpTrophy |
| `SCE_NP_TROPHY_ERROR_TROPHY_ALREADY_UNLOCKED` | `0x8055160C` | trophy already unlocked | libSceNpTrophy |
| `SCE_NP_TROPHY_ERROR_NOT_REGISTERED` | `0x8055160F` | context not registered | libSceNpTrophy |
| `SCE_NP_TROPHY_ERROR_ALREADY_REGISTERED` | `0x80551610` | context already registered | libSceNpTrophy |
| `SCE_NP_TROPHY_ERROR_TITLE_CONF_NOT_INSTALLED` | `0x80551626` | trophy pack not installed | libSceNpTrophy |

Add a row whenever another code is used, with the library that returns it.

Trophies work without PSN (owner decision: a local trophy store that never reads or decrypts
the title's trophy pack; see libs/libSceNpTrophy/include/ps4/libSceNpTrophy.h).

## What each library answers

Local objects work everywhere (library contexts, requests, handles, filters, callbacks): they
need no server. Anything that needs the user's PSN identity fails at its first step, so the
objects built on it (title contexts, user contexts, matching contexts) never exist and every call
that takes their ids answers the library's "not found / invalid id" code.

| Library | Works | Fails as "no PSN account" | Ids that can never exist | Still loud (why) |
|---|---|---|---|---|
| libSceNpManager | requests, callbacks, in-game message contexts / handles / PrepareA | account queries, CheckNpAvailabilityA, CheckPlus: `NOT_SIGNED_UP`; in-game SendDataA: `IN_GAME_MESSAGE_ERROR_NOT_SIGNED_IN` | — | async requests, parental control, Plus events, pre-A in-game Prepare / SendData (signatures not seen); pool statistics on a live context (layout) |
| libSceNpTus | SetThreadParam | TUS / TSS title contexts: `NOT_SIGNED_UP` | every title-context / request id: `COMMUNITY_ERROR_INVALID_ID` | — |
| libSceNpScore | — | title contexts: `NOT_SIGNED_UP` | every title-context / request id: `COMMUNITY_ERROR_INVALID_ID` | — |
| libSceNpMatching2 | Initialize / Terminate | CreateContextA: `MATCHING2_ERROR_NOT_NP_SIGN_IN` | every context id: `MATCHING2_ERROR_CONTEXT_NOT_FOUND` | memory queries once started (layout); SignalingGetLocalNetInfo |
| libSceNpWebApi | library contexts, handles, extended push filters | CreateContextA: `WEBAPI_ERROR_NOT_SIGNED_IN` | user contexts: `USER_CONTEXT_NOT_FOUND`; requests: `REQUEST_NOT_FOUND` | pool statistics (layout), UtilityParseNpId (npId text format), GetErrorCode, plain / service push filters |
| libSceNpAuth | requests, abort, time-outs | authorization code, ID token: `NOT_SIGNED_UP` (NP_AUTH has no sign-in code) | — | async request, poll, wait |
| libSceNpUtility | — | word-filter / lookup title contexts: `NOT_SIGNED_UP` | — | requests on those contexts (NP_UTIL documents no "invalid id" code); bandwidth test |
| libSceNpCommerce | dialog Initialize / Terminate, store icon (recorded) | — | — | dialog Open / UpdateStatus / GetResult: how the dialog ends without PSN is not documented |

Unknown user ids get `SCE_NP_ERROR_USER_NOT_FOUND` in every library.

## Seen in titles

- God of War creates its title-small-storage context with `sceNpTssCreateNpTitleCtxA(0, user)`.
  It treats `SCE_NP_ERROR_NOT_SIGNED_UP` (and `0x80550016`, `SCE_NP_ERROR_NP_TITLE_DAT_NOT_FOUND`)
  as "no online storage" and carries on, which is what a console without a PSN account answers.
  Its NpToolkit2 creates the TUS and ranking title contexts the same way
  (`CreateNpTitleCtxA(service label, user id)`) and creates requests only when that succeeds.
- NpToolkit2 starts matching (`sceNpMatching2Initialize`, result unchecked), the Web API over its
  HTTP context and in-game messages when it starts those services; user and matching contexts come
  later, per user.

## Other codes from the same table

The libraries below take their codes from the same psdevwiki table (same source as above).

| Name | Value | Used by |
|---|---|---|
| `SCE_APP_CONTENT_ERROR_NOT_INITIALIZED` | `0x80D90001` | libSceAppContentUtil |
| `SCE_APP_CONTENT_ERROR_PARAMETER` | `0x80D90002` | libSceAppContentUtil |
| `SCE_APP_CONTENT_ERROR_NOT_FOUND` | `0x80D90005` | libSceAppContentUtil |
| `SCE_HTTP_ERROR_UNKNOWN_SCHEME` | `0x80431061` | libSceHttp (URL scheme other than http/https) |
| `SCE_HTTP_ERROR_BEFORE_SEND` | `0x80431065` | libSceHttp (response queries: no response offline) |
| `SCE_HTTP_ERROR_AFTER_SEND` | `0x80431066` | libSceHttp (request API after the send) |
| `SCE_HTTP_ERROR_UNKNOWN_METHOD` | `0x8043106B` | libSceHttp |
| `SCE_HTTP_ERROR_ABORTED` | `0x80431080` | libSceHttp (a wait ended by sceHttpAbortWaitRequest) |
| `SCE_HTTP_ERROR_OUT_OF_SIZE` | `0x80431104` | libSceHttp (sceHttpUriEscape buffer too small) |
| `SCE_HTTP_ERROR_INVALID_URL` | `0x80433060` | libSceHttp |
| `SCE_HTTP_ERROR_RESOLVER_ENODNS` | `0x80436002` | libSceHttp: every send, see below |

libSceHttp is offline like the rest of the network stack (libSceNetCtl reports "disconnected").
A request's first step is resolving its host. With no network connection the console has no
DNS server, so `sceHttpSendRequest` fails with `SCE_HTTP_ERROR_RESOLVER_ENODNS` ("DNS server not
specified" in the table), in the same call, blocking or not. Bloodborne's non-blocking sender
waits on its epoll handle only after `SCE_HTTP_ERROR_EAGAIN` (`0x80431082`) or
`SCE_HTTP_ERROR_BUSY` (`0x80431021`), so it takes its error path and never waits for an event.
That way `sceHttpWaitRequest` never has to fill a `SceHttpNBEvent`, whose flag values are not
documented: it returns 0 events once the timeout expires. No response is ever received, so the
status code, content length and read calls answer `SCE_HTTP_ERROR_BEFORE_SEND`.
