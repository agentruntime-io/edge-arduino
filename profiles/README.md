# Platform profiles of the examples

Device profiles (compact protocol spec section 2) for the library's example devices. Platform profiles have numbers
1-999. Any workspace can use them, and only the platform publishes them, with the sysadmin route
`POST /internal/sysadmin/edge/profiles` and the body `{number, slug, name, description, version, document}`, where
`document` is the file's contents. Publishing is idempotent: the same document again changes nothing.

| Number | Slug | File | Example | Status |
|---|---|---|---|---|
| 1 | `platform.relay_button` | `platform.relay_button.json` | `ProfileRelayButton` (also the device of `RelayButton`, `PicoWRelayButton`, `ESP8266RelayButton`) | published at the 0.4.0 release; wire hash `c6ca94200b9a4f52…` (v1) |
| 2 | `platform.relay` | `platform.relay.json` | `ProvisionedRelay`, `OtaRelay` | defined, not published |
| 3 | `platform.garden_thermometer` | `platform.garden_thermometer.json` | `MqttSleepySensor` | defined, not published |
| 4 | `platform.snack_dispenser` | `platform.snack_dispenser.json` | `ReliableDispenser` | defined, not published |

Profiles 2-4 are published once an example sends them: the full build can (`edge.useProfile()`), but those examples
still describe themselves in the sketch. A generated header (`examples/ProfileRelayButton/relay_button_profile.h`) comes
from the published version: Console > Devices > Profiles > Download Arduino header, or
`agentruntime edge profile code platform.relay_button@1 --lang arduino`.

`examples/ProfileRelayButton/profile.json` is the same document as `platform.relay_button.json`. Change both together,
and only as a new version: a published version's wire is frozen.
