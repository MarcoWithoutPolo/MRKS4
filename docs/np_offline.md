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
| `SCE_NP_ERROR_USER_NOT_FOUND` | `0x80550007` | user not found | libSceNpManager, libSceNpTus |
| `SCE_NP_ERROR_NOT_SIGNED_UP` | `0x8055000A` | called in the not signed-up state | libSceNpManager, libSceNpTus |

| `SCE_NP_TROPHY_ERROR_INVALID_TROPHY_ID` | `0x8055160A` | invalid trophy id | libSceNpTrophy |
| `SCE_NP_TROPHY_ERROR_TROPHY_ALREADY_UNLOCKED` | `0x8055160C` | trophy already unlocked | libSceNpTrophy |
| `SCE_NP_TROPHY_ERROR_NOT_REGISTERED` | `0x8055160F` | context not registered | libSceNpTrophy |
| `SCE_NP_TROPHY_ERROR_ALREADY_REGISTERED` | `0x80551610` | context already registered | libSceNpTrophy |
| `SCE_NP_TROPHY_ERROR_TITLE_CONF_NOT_INSTALLED` | `0x80551626` | trophy pack not installed | libSceNpTrophy |

Add a row whenever another code is used, with the library that returns it.

Trophies work without PSN (owner decision: a local trophy store that never reads or decrypts
the title's trophy pack; see libs/libSceNpTrophy/include/ps4/libSceNpTrophy.h).

## Seen in titles

- God of War creates its title-small-storage context with `sceNpTssCreateNpTitleCtxA(0, user)`.
  It treats `SCE_NP_ERROR_NOT_SIGNED_UP` (and `0x80550016`, `SCE_NP_ERROR_NP_TITLE_DAT_NOT_FOUND`)
  as "no online storage" and carries on, which is what a console without a PSN account answers.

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
