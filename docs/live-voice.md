# Live voice

By default a gadget works in steps: Hermes transcribes your recording, the agent writes a reply, and text-to-speech reads it. That works with any model and any speech provider, and each step adds a delay.

With live voice, a speech-to-speech model does the listening and the talking. It hears you while you speak and answers in its own voice. Hermes stays the brain: the model hands over anything that needs your memory, files, tools or an action, and says what Hermes answered.

It is off unless you turn it on. The only provider is OpenAI's GPT-Live.

> Live voice has been tested with the simulator and a stand-in for the voice service, not yet with OpenAI's service or on a board. Please [report](https://github.com/Adolanium/hermes-gadget-sdk/issues/166) what you see.

## Before you turn it on

- **Your voice goes to OpenAI.** The raw audio of each recording is sent there, with the last exchanges of the conversation. In the usual flow, audio goes only to the speech-to-text provider you chose, which may be your own computer.
- **It is billed by the minute while the session is open**, silence included, on top of what Hermes's own model costs. See [OpenAI's pricing](https://developers.openai.com/api/docs/pricing#live-session-duration). The session opens when you start to speak and closes after a minute without conversation (`idle_timeout_s`).
- **The key stays on the Hermes computer.** The gadget never sees it.

## Turn it on

1. Put your OpenAI key in `~/.hermes/.env`:

   ```bash
   OPENAI_API_KEY=sk-...
   ```

2. Add `live` to the gadget platform in `~/.hermes/config.yaml`:

   ```yaml
   platforms:
     gadget:
       extra:
         live:
           provider: openai
   ```

3. Restart the gateway.

Then talk to the gadget as before. Hold to talk, tap to talk, interrupting a reply and CANCEL work the same way.

| Setting | Default | |
|---|---|---|
| `provider` | `openai` | The voice service |
| `model` | `gpt-live-1.2` | Its model |
| `voice` | the service's own | The voice it speaks with |
| `api_key_env` | `OPENAI_API_KEY` | The name of the secret in `.env` that holds the key |
| `devices` | every gadget | Names or ids of the only gadgets that use it: `[kitchen]` |
| `idle_timeout_s` | `60` | Close the session after this many seconds without conversation, from 5 to 600. A new session starts with the last exchanges |
| `enabled` | `true` | `false` turns it off and keeps the settings |

## What goes where

- **Small talk stays with the voice model.** Hermes sees it as context with the next request it gets, not as messages of its own, so it may never reach Hermes's memory.
- **Requests run as ordinary Hermes turns** in the gadget's profile, with its approvals and questions. The voice model says the answer, and the screen shows Hermes's own text.
- **Typed messages go to Hermes** and are answered as usual.
- **These never use live voice:** a gadget that isn't paired, has no speaker or is in [interpreter mode](using-gadget.md#interpreter-mode); a chat with `/voice off`; and a recording sent again after a lost connection.

A new conversation (holding CANCEL), a change of profile and a lost connection all end the live conversation.

## When the service fails

If there is no connection within a few seconds, or the service fails or stays silent before it answered, the recording takes the usual way through Hermes. The gadget says so once when it can't connect, and tries again after 30 seconds. If the voice drops while Hermes is working, Hermes's own text-to-speech says the answer. If it drops in the middle of a spoken reply, the gadget says that live voice stopped.

The gateway's log has the reason: look for `live voice`. A log line when each session closes gives the seconds used. A missing key or a wrong setting is logged at start, and gadgets then talk the usual way.

## Another provider

`plugin/live.py` keeps the service behind two small interfaces. A `Provider` opens a session, and its `Link` takes audio and yields what the service heard, said and asked. Add a class, register it in `PROVIDERS`, and the device side needs no change.
