# Uploading into a console

Use only for an authorized draft upload. This is observed behaviour of consoles and of the
browser tools, not a promise. What one portal's console does is in that portal's file,
`features/platform-sdk/references/portals/<portal>.md`.

## Files over 10 MB

The browser `file_upload` tool may cap a call at 10 MB in total and silently truncate the
file. Check the size and hash after the upload. If the cap applies, a larger file goes in
whole or not at all:

1. `split -b 6000000 -d <file> part_` locally, and take the source's SHA-256.
2. Send each part in its own `file_upload` call into an `<input type=file>` injected on
   the page (several parts per call while their sum stays under the cap).
3. Read each part with `arrayBuffer()`, concatenate **in part order** into one `Blob`,
   and build a `File` from it.
4. Compare the reassembled SHA-256 with the source before handing it to the site's upload
   call. A mismatch means a part is missing or out of order.

Two things stay the lead's: a **directory input** and a widget that needs the browser to
decode the file. A local HTTP server is no way around: a console with a strict CSP refuses
to fetch from it.

## When the widget stays silent

A file input that swallows a file without a request, an error or a message usually runs a
validator that never settles. Find that out before changing the file.

## Driving the console API

Read the console's own requests during an authorized edit, or its payload builders, before
using an undocumented call. Do not change draft fields only to discover the API, and do
not extract credentials.

Read the draft back through the API after every write: the form's percentages lag. Watch
the processing status of a video instead of guessing from the form.
