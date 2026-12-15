# AXIS events, MQTT and webhooks

Face Recognition Lab emits decisions after the runtime's quality, stability and
cooldown checks. It also publishes a separate face-presence state. Event output
runs independently of video inference, so an unreachable webhook does not block
the video worker.

The GUI reports what the application can observe: acceptance by AXIS Event
Service, or an HTTP acknowledgement from a webhook. It does not claim that an
MQTT broker received a message or that another system completed an action.

## Filter delivery in the application

Under **Events → Delivery rules**, add up to 16 rules. The following behavior
applies to camera Rules, the native MQTT event publisher and webhooks.

- With an empty list, the application sends stable recognized and unknown
  decisions to every enabled output. Saving after removing the last rule
  restores that default.
- A nonempty list allows only events matching an enabled rule. All conditions
  within a rule must match. Multiple matching rules still send a single event
  to each selected channel. Disabling every rule blocks routed events.
- The stateful `FacePresent` signal and manually requested integration tests
  remain independent of this list. Disable AXIS events to turn off presence.
- A channel must also be enabled in **Settings**. Select **AXIS · MQTT** to
  send through AXIS Event Service. The camera's MQTT publication settings
  determine broker forwarding.
- The rule cooldown applies across all matching people for that rule and
  channel. It starts when queued and resets when the list changes or the app
  restarts. The existing per-track event cooldown applies first.
- A UTC schedule uses an inclusive start minute and exclusive end minute.
  Equal endpoints cover a full day. In an overnight window, the selected day
  is the day when the interval starts. Check the camera clock before testing.

**Privacy, retries and HTTPS mirrors** controls the outbound payload.
Enabling identity redaction removes names, person IDs, groups and capture IDs
after applying filters. Type, known flag, zone, scores, face count and time
remain visible. Local history and any data sent before saving are unchanged.
Changing a rule or redaction cancels queued work. A request already in progress
might have reached its destination.

### Settings API

Send partial JSON to `POST api.cgi?op=settings` on the application path through
the authenticated administrator session. Obtain a fresh `csrf_token` from
`GET api.cgi?op=session` first and send `X-FaceLab-CSRF` with its value,
`X-FaceLab-Request: 1` and `Content-Type: application/json`. Protect the
session and use same-origin requests. This example forwards selected
recognition events to a preconfigured webhook on weekdays, plus changes in
face count and analysis health to the camera.

```json
{
  "event_rules": [
    {
      "type": "recognized",
      "channel": "webhook",
      "min_quality": 75,
      "min_similarity": 0.65,
      "weekdays": 62,
      "start_minute": 480,
      "end_minute": 1020,
      "cooldown_seconds": 15
    },
    {"type": "count", "channel": "axis", "min_faces": 2},
    {"type": "fault", "channel": "axis"},
    {"type": "recovered", "channel": "axis"}
  ],
  "event_redact_identity": true,
  "webhook_retries": 2,
  "webhook_timeout_ms": 3000,
  "webhook_mirrors": []
}
```

| Rule field | Allowed values |
| --- | --- |
| `type` (required) | `recognized`, `unknown`, `identity` (either decision), `count`, `fault`, `recovered` |
| `channel` (required) | `axis`, `webhook` or `all` |
| `enabled` | Boolean, defaults to true |
| `person_id`, `group_id` | Gallery IDs, recognized events only |
| `min_similarity` | Cosine threshold from 0 to 1, recognized events only |
| `zone_id`, `min_quality` | Include-zone name and 0–100 quality threshold, identity decisions only |
| `min_faces` | 0–100, identity decisions or count changes |
| `weekdays` | Integer mask 1–127. Sunday is 1, Monday 2, Tuesday 4 and so on through Saturday 64. Default 127 |
| `start_minute`, `end_minute` | 0–1439 UTC, default 0 for each |
| `cooldown_seconds` | 0–86400, default 0 |

Unspecified ID filters match any ID. Unspecified numeric thresholds are
disabled. A deleted person or group, or a renamed zone, will no longer match
its old value. Review rules after gallery and zone changes. A count event
requires a changed number of detected faces stable across `confirm_frames`.
A fault or recovery is a transition in the analysis process. Detect a powered-off
or disconnected camera with external monitoring.

## Native AXIS events and Rules

The application declares these topics beneath
`tnsaxis:CameraApplicationPlatform/FaceRecognitionLab`:

| Topic suffix | Kind | Data | Intended use |
| --- | --- | --- | --- |
| `FacePresent` | Stateful | `active: boolean` | At least one detected face is currently present. |
| `Recognized` | Stateless | `active: true` | A stable match passed the recognition gates and cooldown. |
| `Unknown` | Stateless | `active: true` | A stable unknown decision passed the quality gates and cooldown. |
| `FaceCount` | Stateless | `active: true` | A stable count change passed a count rule. |
| `AnalysisFault` | Stateless | `active: true` | The analysis process reported a fault and matched a fault rule. |
| `AnalysisRecovered` | Stateless | `active: true` | Analysis resumed and matched a recovery rule. |
| `Recognition` | Stateless metadata | Event identifier, decision, identity, scores, time, capture identifier | Detailed event-stream and MQTT integration. |

`Unknown` means that the captured face did not pass the configured match decision.
It does not prove that a different person is present. A poor view of an enrolled
person can still produce an unknown result.

The first six declarations have one boolean data field and no source fields.
This follows the AXEvent restriction that action triggers have exactly one data
field and at most one source field. The metadata declaration has several data
fields and is not the boolean Rules condition. See the official
[AXEvent key/value API](https://developer.axis.com/acap/api/src/api/axevent/html/ax__event__key__value__set_8h.html)
and [AXIS send-event example](https://github.com/AxisCommunications/acap-native-sdk-examples/tree/main/axevent/send_event).

### Configure a camera rule

1. Start Face Recognition Lab and enable **AXIS events** in its settings.
2. Wait until the integration shows native event declarations ready. A failed
   declaration is reported as an error, rather than treated as a successful send.
3. Open the camera's normal device settings at `/camera/index.html`.
4. Go to **System > Events > Rules** and add a rule.
5. Find the application conditions under **Applications / Face Recognition Lab**
   (the exact grouping label can vary with the device interface).
6. Select **Recognized person**, **Unknown person**, or **Face present**, then
   choose the action supported by your camera and integration.
7. Validate the rule with an actual stable recognition or unknown decision.

The app's **Send AXIS test event** operation sends a `Recognition` metadata event with
`type: "test"`. It deliberately does not impersonate a recognized person or
activate the `Recognized`/`Unknown` conditions. This lets an event-stream consumer
be tested without generating a face decision.

On normal shutdown the dispatcher attempts to clear `FacePresent`, then removes
its declarations. Abrupt power loss cannot send a final state change; consumers
should also monitor camera/application availability.

## MQTT through the camera's native MQTT publisher

The app uses AXIS OS's existing MQTT client and Event Bridge. Broker credentials,
TLS configuration and reconnection belong to the camera configuration. The app
does not open a second MQTT client. Its explicit publishing action adds its own
event filter while preserving the rest of the camera's publication settings.

### Check and enable from the app

In the app's integration panel, **Check MQTT status** queries the camera's MQTT
client state and event publication configuration. A reported connection means
the camera's API reports a connected client; it does not verify receipt of a
particular face event.

After configuring a broker in the camera interface, enable and save the app's
**AXIS events** output. **Enable Face Lab publishing** explicitly adds the app's
event filter after confirmation. It reads the current settings, preserves the
complete configuration and other filters, writes the merged result, then reads
it back. It does not change broker credentials, activate the MQTT client, or
replace topic-prefix settings. Unsupported API versions and failed reads stay
unverified and leave manual setup available.

The GUI probes each MQTT endpoint with `getSupportedVersions` and uses a supported
1.x version for these documented methods. Its client-status request is
`getClientStatus` at `/axis-cgi/mqtt/client.cgi`; only
`data.status.state` and `data.status.connectionStatus` are needed. The response's
broker configuration is not displayed or stored. Source:
[MQTT client API](https://developer.axis.com/vapix/network-video/mqtt-client-api/).

### Camera interface setup

1. Open device settings and go to **System > MQTT**.
2. Configure the MQTT client for your broker, including the broker's required
   authentication and TLS settings. Verify the camera reports **Connected**.
3. In **MQTT publication**, add the Face Recognition Lab conditions. Select the
   `Recognition` metadata topic when the receiving system needs a name and score.
4. For recognition messages use **Retain: None** so a new subscriber does not
   treat an old observation as a new sighting. QoS 1 is a useful starting point;
   consumers must tolerate duplicate messages.
5. Observe actual messages in your receiving application or MQTT client. Camera
   connection status alone does not establish that the correct topics were selected.

The official [AXIS OS interface help](https://help.axis.com/en-us/axis-os-web-interface-help)
describes the MQTT client and publication settings. A deep link may vary by AXIS
OS interface revision; opening `/camera/index.html` and navigating to
**System > MQTT** is the fallback.

### Exact event filter

For the VAPIX MQTT Event Bridge, the full application subtree is:

```text
axis:CameraApplicationPlatform/FaceRecognitionLab//.
```

For only rich recognition messages:

```text
axis:CameraApplicationPlatform/FaceRecognitionLab/Recognition
```

These are **AXIS event filters**, not the literal MQTT subscription string.
Published MQTT topic names depend on the camera's topic prefix and its
namespace/condition settings. Confirm the resulting topic in the broker.

### Optional API setup: preserve existing configuration

The authenticated administrator API is `POST /axis-cgi/mqtt/event.cgi`.
First discover supported versions, then retrieve the existing publication
configuration. The following request uses the documented version 1.0 fields:

```json
{
  "apiVersion": "1.0",
  "method": "getEventPublicationConfig",
  "params": {}
}
```

Preserve `data.eventPublicationConfig`. Add this entry to its `eventFilterList`
only if an existing filter does not already cover the same events:

```json
{
  "topicFilter": "axis:CameraApplicationPlatform/FaceRecognitionLab//.",
  "qos": 1,
  "retain": "none"
}
```

Send the **entire merged configuration** as `params` of
`configureEventPublication`. Do not send an array containing only the new entry
on an already configured camera. Preserve other event filters and topic settings.
Overlapping filters can publish duplicates. Check the JSON response for `error`,
even when HTTP status is 200, then read the configuration back and verify broker
receipt. Source: [MQTT Event Bridge API](https://developer.axis.com/vapix/network-video/mqtt-event-bridge/).

`Recognition` carries `event_id`, `type`, `timestamp`, `person_id`, `person_name`,
`capture_id`, `known`, `detection_score`, `similarity`, `zone_id`, `group_ids`,
`quality` and `face_count` as AXIS event data fields. Group IDs are encoded as
a JSON array string on the native channel.
The camera wraps these in its own MQTT event envelope; it is not the webhook JSON
envelope shown below. An unknown or test event carries empty identity fields.

The dispatcher's MQTT status remains **camera managed / unverified** because it
does not observe broker acknowledgements. The GUI's separately queried camera
connection and publication states can be verified by a successful API read.
The native `sent` counter only confirms AXIS Event Service acceptance. End-to-end
message delivery must be checked at the receiver.

## Import the Node-RED receiver

1. Import [face-lab.json](face-lab.json) in Node-RED.
   The flow uses built-in nodes. Configure HTTPS on the receiver, restrict
   access to the camera network and limit request bodies to 16 KiB.
2. Set `FACE_LAB_TOKEN` in the Node-RED runtime environment to a random
   secret of 24–512 printable ASCII characters without spaces, then restart
   Node-RED. Keep the value out of flow exports. An unset or invalid secret
   causes the receiver to return HTTP 503.
3. Deploy the flow. In the camera app, enter
   `https://receiver.example/face-lab/events` with your own hostname and
   any configured HTTP node root prefix. Save the same secret as the
   webhook bearer token. The camera must trust the server certificate.
4. Use **Send webhook test event**. Check for `test` in the Node-RED debug
   sidebar and HTTP 202 on the camera. The debug nodes display only the event
   type. Attach downstream nodes to the Function outputs for recognized,
   unknown, count/health, or test events. Each receives normalized
   `msg.payload` and `msg.source`. The HTTP response stays on output 1.
5. For MQTT, connect your existing trusted **MQTT In** subscription for the
   camera's `Recognition` topic via a **Link Out** to the supplied **Link In**.
   Enforce broker TLS and publishing ACLs. Use the standard AXIS JSON envelope
   with `topic` and `message.data`. Check the actual broker topic and payload
   on your device. The input ignores retained events and other topics.
   Leave the input disconnected for webhook-only operation.

The receiver checks the event envelope and returns HTTP 401 for a wrong token,
400 for an invalid payload, 202 on acceptance and 200 for a duplicate.
It suppresses repeated IDs across both inputs using the latest 512 IDs for
up to two minutes in node context. Configure volatile context if your
deployment persists node state. Restarting can clear that cache. Durable
downstream operations need their own idempotency checks. See
[Node-RED environment variables](https://nodered.org/docs/user-guide/environment-variables)
and [Function outputs](https://nodered.org/docs/user-guide/writing-functions).

## Webhook setup and payload

In the app's integration settings, enable the webhook, enter its HTTP(S) URL,
optionally enter a bearer token, and save. Use **Send webhook test event**, then inspect the
matching event's delivery result. A test is routed only to the requested channel.

The request is a JSON `POST` with `Content-Type: application/json` and an
`Idempotency-Key` header equal to `event_id`. When configured, authentication is
`Authorization: Bearer <token>`. URL user information and fragments are rejected.
Use HTTPS. A bearer token requires HTTPS for all remote destinations. An older
plain HTTP configuration still loads, but the worker refuses to send credentials
outside numeric loopback. When changing a URL with a saved token, enter a new
token or explicitly clear it.

Optional `webhook_mirrors` accepts up to two distinct HTTPS URLs without query
strings or credentials. Each receives the same payload and idempotency key.
Only the primary destination receives the bearer token. The example Node-RED
receiver therefore belongs on the primary endpoint. The worker delivers
sequentially. A slow destination can delay other webhooks. A mixed result is
reported as a failure with a count of acknowledgements.

Example payload for an enrolled reference named `Example Person`:

```json
{
  "schema_version": 1,
  "application": "face_recognition",
  "event_id": "e-example-001",
  "type": "recognized",
  "timestamp": "2026-12-09T10:00:00Z",
  "known": true,
  "person_id": "p-example",
  "person_name": "Example Person",
  "capture_id": "c-example",
  "identity_redacted": false,
  "group_ids": ["g-example"],
  "zone_id": "Entrance",
  "quality": 88,
  "face_count": 2,
  "detection_score": 0.98,
  "similarity": 0.73,
  "score_semantics": {
    "detection_score": "model_confidence",
    "similarity": "cosine_similarity",
    "calibrated_probability": false
  }
}
```

`type` is `recognized`, `unknown`, `count`, `fault`, `recovered` or `test`. Scores
apply to identity decisions only. Similarity is a cosine score in
`[-1, 1]`, not the probability that the name is correct. A score of `0.73` must not
be advertised by an integration as “73% identity accuracy.” Detection confidence
is also a model score, not a measured deployment accuracy rate.

Names, identity identifiers, timestamps and observations can be sensitive.
Configure an intended receiver before enabling output. Payloads contain no
photographs, image URLs, biometric embeddings, camera passwords or OAK. Keep
enrollment backups and webhook credentials out of the public repository.

### Delivery behaviour and counters

| Field/status | Meaning |
| --- | --- |
| `queued` | Total logical events accepted into that channel's queue since start. |
| `pending` | Current events waiting in that channel's queue. |
| `sent` / GUI `delivered` | AXIS: both decision/metadata sends accepted by the platform. Webhook: completed HTTP response in 200–299. |
| `filtered` | Per-channel decisions blocked by rules or cooldown. |
| `retries` | Additional HTTP attempts made by the webhook worker. |
| `failed` | Validation, registration, transport, or receiver failure. A timed-out request may already have reached the receiver. |
| `dropped` | Queue overflow, queue expiry, a configuration change, or shutdown before dispatch. |
| `ready` | Local channel readiness. It does not assert receiver availability or MQTT broker receipt. |
| `last_http` | Last webhook HTTP response status, or 0 when none was obtained. |
| `error` | Sanitized diagnostic; no endpoint URL, token or receiver body. |

Each channel has a default 100-entry queue. Events waiting more than 60 seconds
expire. The per-attempt timeout defaults to 3 seconds and accepts 500–10000 ms.
The connection timeout is capped at 1.5 seconds. Response bodies are discarded
and limited to 64 KiB. Redirects are blocked. The worker makes one attempt per
destination by default. Configure 0–3 retries for transient network failures or
HTTP 408, 429, 500, 502, 503 and 504. Delays begin at 250 ms and double with each
retry. A longer `Retry-After` takes precedence within the 60-second queue lifetime.
Each retry uses the same event ID. Receiving systems should deduplicate by
`event_id` because an HTTP timeout can follow a successful receipt.

Changing a webhook destination or credential cancels its queued work and asks an
active transfer to stop. That transfer may already have reached the old receiver.
Queues are in memory and are not replayed after restart. Counters reset when the
app process restarts; event history and these counters have different lifetimes.

HTTPS always verifies certificate chains and hostnames. The application uses the
bundled `certs/ca-certificates.crt`, with the system CA bundle as a fallback. A
private CA must be placed in an appropriate trusted bundle; there is no
“ignore certificate errors” switch. See the official
[libcurl certificate verification documentation](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYPEER.html).

## Developer checks

Camera build dependencies are `axevent`, `glib-2.0`, `libcurl`, and pthread support.
The official AXIS event and curl examples do not add special event/network D-Bus
permissions to the manifest. The rest of this application has its own video,
overlay and HTTP resource requirements.

Run the host integration checks from the repository root:

```sh
python -m unittest discover -s tests -p 'test_event_dispatch.py' -v
node tests/test_node_red.cjs
```

These tests require Python 3, a C++17 compiler, `pkg-config`, libcurl development
headers and the `openssl` command. They compile `app/event_dispatch.cpp` with
`-DFACE_LAB_NO_AXEVENT` and exercise actual localhost HTTP and HTTPS servers.
They check acknowledgements, failures, redirects, bounded queues, cancellation,
certificate trust, hostnames, filter deadlines, retries, payload redaction and
mirror credential isolation. The Node.js test executes the imported Function
code with fixture messages. The host flag explicitly marks native AXIS
events unavailable. It does not simulate a successful camera event service.

Native declaration registration, Rules visibility, MQTT publication, TLS trust
on AXIS OS and resource behaviour still require the target-camera validation
record described in [VALIDATION.md](VALIDATION.md).
