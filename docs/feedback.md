# Feedback on Xbox

Open **Settings → Help & Feedback → Send feedback**. Choose **Request a feature**
or **Report a bug**, write a message with the controller keyboard or your
physical keyboard, then review it and select **Send feedback**. The review
screen shows the build and console model. Bug reports can include an optional
game selected from the library.

When Tiramisu recovers from a game launch failure, **Report this issue** opens
a bug draft. **Include launch details** adds the game, error code and, when
available, an opaque reference to the automatic launch or crash report.
No log file, save, account information, or install identifier is attached.
Turning off automatic crash reporting still permits manual submissions.
A network failure leaves the draft open for a retry.

## Existing telemetry service integration

Mount `tools/telemetry-server/feedback.mjs` on the same HTTPS listener as the
existing telemetry ingestion route. Pass requests whose exact path is the
existing upload path plus `/feedback` to the returned handler before any
static or public routes. Create the handler once at startup.

```js
import { createFeedbackHandler, validLaunchId } from './feedback.mjs';

const handleFeedback = await createFeedbackHandler({
  inbox: '/path/to/private/service-state/feedback',
});

// In the existing request handler, where telemetryUploadPath is configured
if (request.url === telemetryUploadPath + '/feedback') {
  return handleFeedback(request, response);
}

// In the existing crash/launch field allowlist
if (validLaunchId(body.launch_id)) row.launch_id = body.launch_id;
```

Use an owner-only inbox outside the document root and the crash feed's
directory. The handler writes one record per submission and accepts identical
retries for the same ID. It checks record fields and content type, limits
payloads, rate-limits by the observed connection, and caps the inbox size.
The endpoint accepts submissions only. Keep the existing public dashboard
and the crash read key separate from this inbox. Use the local CLI to review
submissions by category in newest-first order.

```bash
node tools/telemetry-server/list-feedback.mjs /path/to/private/service-state/feedback feature
node tools/telemetry-server/list-feedback.mjs /path/to/private/service-state/feedback bug
node --test tools/telemetry-server/feedback.test.mjs
```

Use one writer process for this file-based inbox. When proxying the endpoint,
also configure per-client rate limits at the trusted ingress since the Node
process may see the proxy address for every request. Filter crash data by an
exact `launch_id` match when an authorized operator opens a linked bug.
Keep feedback text as plain data when rendering or exporting it.

Before including the button in a public package, verify the live route with
an authorized synthetic submission and confirm the new record appears only
in its chosen category. Verify that the existing crash ingestion and read
feed still work, including the new optional reference field.
