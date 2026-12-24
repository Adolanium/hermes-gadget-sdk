// The Gadgets tab of the Hermes web dashboard: the devices this Hermes knows, pairing approval, a
// diagnostics report from each connected device, and the status tiles.
//
// Source of dist/index.js. Build it with `npm run build:dashboard-tab` in site/ (esbuild, React
// from the dashboard's plugin SDK, IIFE output); site's `npm test` fails when dist/index.js is
// older than this file. React and the UI components come from window.__HERMES_PLUGIN_SDK__.

const SDK = window.__HERMES_PLUGIN_SDK__;
const React = SDK.React;
const { useCallback, useEffect, useState } = SDK.hooks;
const { Badge, Button, Card, CardContent, CardHeader, CardTitle, Input } = SDK.components;
const { timeAgo } = SDK.utils;

const API = "/api/plugins/gadget";

// The dashboard adds the selected profile to its own profile-scoped requests, but not to plugin
// routes (/api/plugins/ is not among them). The route resolves the plugin's data directory from
// `?profile=`, so pass along the one the dashboard page was opened with, when there is one.
let latestRequest = 0;  // the number of the last /devices request the tab made
let activeRequest = null;  // the AbortController of the request in flight, cancelled on leaving the tab

function apiUrl(path, params) {
  const query = new URLSearchParams(params);
  const profile = new URLSearchParams(window.location.search).get("profile");
  if (profile) query.set("profile", profile);
  const text = query.toString();
  return text ? `${API}${path}?${text}` : `${API}${path}`;
}

// Every POST route answers {ok, error}: a refusal is an answer, not an HTTP error.
function post(path, params, timeoutMs = REQUEST_TIMEOUT_MS) {
  const abort = new AbortController();
  const timeout = setTimeout(() => abort.abort(), timeoutMs);
  return SDK.fetchJSON(apiUrl(path, params), { method: "POST", signal: abort.signal })
    .then((r) => {
      if (!r || !r.ok) throw new Error((r && r.error) || "Hermes did not accept the change");
      return r;
    })
    .catch((e) => { throw abort.signal.aborted ? new Error(TIMED_OUT) : e; })
    .finally(() => clearTimeout(timeout));
}

function devicesUrl() {
  return apiUrl("/devices");
}
const REFRESH_MS = 10000;
// The SDK's fetch has no timeout: a request that never answers would stop the polling for good,
// or leave a button disabled.
const REQUEST_TIMEOUT_MS = 15000;
const REPORT_TIMEOUT_MS = 60000;  // the device collects its report first
const TIMED_OUT = "The Hermes dashboard did not answer in time";

function errorText(err) {
  return String((err && err.message) || err).replace(/^Error:\s*/, "");
}

function when(ts) {
  if (typeof ts !== "number") return "-";
  return timeAgo(ts);
}

function fullDate(ts) {
  return typeof ts === "number" ? new Date(ts * 1000).toLocaleString() : "";
}

// Newer dashboards style a Badge by `tone`, older ones by `variant`; each ignores the other.
function Status({ device }) {
  const pending = device.pending ? <Badge tone="warning" variant="outline">Waiting to pair</Badge> : null;
  // A device that is connected but not yet approved is both: online, and waiting to pair.
  if (device.online) {
    return <span className="inline-flex gap-1"><Badge tone="success" variant="default">Online</Badge>{pending}</span>;
  }
  return pending || <Badge tone="outline" variant="secondary">Offline</Badge>;
}

function Battery({ battery }) {
  if (!battery) return <span className="text-muted-foreground">-</span>;
  const parts = [];
  if (typeof battery.battery_percent === "number") parts.push(`${Math.round(battery.battery_percent)}%`);
  else if (typeof battery.battery_mv === "number") parts.push(`${(battery.battery_mv / 1000).toFixed(2)} V`);
  if (battery.charging) parts.push("charging");
  else if (battery.external_power) parts.push("on USB");
  if (battery.battery_present === false && !parts.length) parts.push("no battery");
  return <span>{parts.join(", ") || "-"}</span>;
}

function GatewayNote({ gateway, count }) {
  if (gateway.running || !count) return null;
  const since = typeof gateway.updated_at === "number" ? ` Its last report was ${when(gateway.updated_at)}.` : "";
  return (
    <p className="text-sm text-muted-foreground">
      The gateway is not running, or has not reported yet, so online state and battery are unknown.{since}
      {" "}Start it with <code>hermes gateway run</code>.
    </p>
  );
}

// Saves a connected device's diagnostics report, with the gateway's recent log, as a text file:
// what `hermes gadget diag` saves, for a bug report.
function SaveReport({ device }) {
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const save = useCallback(() => {
    setBusy(true);
    setError("");
    post(`/devices/${encodeURIComponent(device.id)}/diag`, undefined, REPORT_TIMEOUT_MS)
      .then((r) => {
        const url = URL.createObjectURL(new Blob([r.text || ""], { type: "text/plain" }));
        const link = document.createElement("a");
        link.href = url;
        link.download = r.file || "hermes-gadget-diag.txt";
        document.body.appendChild(link);
        link.click();
        link.remove();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
      })
      .catch((e) => setError(errorText(e)))
      .finally(() => setBusy(false));
  }, [device.id]);
  if (!device.online) return null;
  return (
    <div className="flex flex-col gap-1">
      <Button variant="outline" size="sm" onClick={save} disabled={busy}>
        {busy ? "Asking the device..." : "Save diagnostics report"}
      </Button>
      {error && <span className="text-xs text-destructive">{error}</span>}
    </div>
  );
}

function DeviceTable({ devices }) {
  const cell = "px-3 py-2 text-left align-top";
  return (
    <div className="overflow-x-auto">
      <table className="w-full text-sm">
        <thead className="text-xs uppercase text-muted-foreground">
          <tr>
            <th className={cell}>Device</th>
            <th className={cell}>Status</th>
            <th className={cell}>Battery</th>
            <th className={cell}>Board</th>
            <th className={cell}>Firmware</th>
            <th className={cell}>Last seen</th>
            <th className={cell}><span className="sr-only">Report</span></th>
          </tr>
        </thead>
        <tbody>
          {devices.map((d) => (
            <tr key={d.id} className="border-t border-border">
              <td className={cell}>
                <div className="font-medium">{d.name || d.id}</div>
                <div className="font-mono text-xs text-muted-foreground">{d.id}</div>
              </td>
              <td className={cell}><Status device={d} /></td>
              <td className={cell}><Battery battery={d.online ? d.battery : null} /></td>
              <td className={cell}>{d.board || "-"}</td>
              <td className={cell + " font-mono"}>{d.firmware || "-"}</td>
              <td className={cell} title={fullDate(d.online ? d.connected_at : d.last_seen)}>
                {d.online ? "now" : when(d.last_seen)}
              </td>
              <td className={cell}><SaveReport device={d} /></td>
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  );
}

// Devices showing a pairing code. The code is on the device's screen too, so whoever approves can
// check that it is the one in front of them.
function Pairing({ waiting, onChange }) {
  const [busy, setBusy] = useState("");
  const [error, setError] = useState("");
  const approve = (device) => {
    setBusy(device.id);
    setError("");
    post(`/pairing/${encodeURIComponent(device.id)}/approve`, { code: device.code })
      .catch((e) => setError(errorText(e)))
      .finally(() => { setBusy(""); onChange(); });
  };
  if (!waiting.length && !error) return null;
  return (
    <Card>
      <CardHeader><CardTitle>Waiting to pair</CardTitle></CardHeader>
      <CardContent>
        <div className="flex flex-col gap-3">
          <p className="text-sm text-muted-foreground">
            Approve a gadget only when its screen shows the same code.
          </p>
          {waiting.map((d) => (
            <div key={d.id} className="flex flex-wrap items-center justify-between gap-2">
              <div>
                <div className="font-medium">{d.name}</div>
                <div className="font-mono text-xs text-muted-foreground">{d.id}{d.board && `, ${d.board}`}</div>
              </div>
              <div className="flex items-center gap-3">
                <span className="font-mono">{d.code}</span>
                <Button size="sm" onClick={() => approve(d)} disabled={!!busy} aria-label={`Approve ${d.name}`}>
                  {busy === d.id ? "Approving..." : "Approve"}
                </Button>
              </div>
            </div>
          ))}
          {error && <p role="alert" className="text-sm text-destructive">{error}</p>}
        </div>
      </CardContent>
    </Card>
  );
}

const STATE_TEXT = { ok: "OK", warn: "Warning", bad: "Problem" };
const STATE_TONE = { ok: "success", warn: "warning", bad: "destructive" };
const NEW_TILE = { name: "", value: "", state: "" };

// The status tiles, as `hermes gadget tile` sets them.
function Tiles({ data, onChange }) {
  const [draft, setDraft] = useState(NEW_TILE);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const change = (path, params, done) => {
    setBusy(true);
    setError("");
    post(path, params)
      .then(() => { if (done) done(); })
      .catch((e) => setError(errorText(e)))
      .finally(() => { setBusy(false); onChange(); });
  };
  const field = (key) => (e) => { const value = e.target.value; setDraft((d) => ({ ...d, [key]: value })); };
  const save = (e) => {
    e.preventDefault();
    // Typing on while it saves makes a new draft, which stays.
    change("/tiles", draft, () => setDraft((d) => (d === draft ? NEW_TILE : d)));
  };
  return (
    <Card>
      <CardHeader>
        <CardTitle>Status tiles</CardTitle>
        <p className="text-sm text-muted-foreground">
          Up to {data.max} lines every gadget shows on its dashboard. Setting a name again replaces that tile.
        </p>
      </CardHeader>
      <CardContent>
        <div className="flex flex-col gap-3">
          {data.tiles.map((t) => (
            <div key={t.id} className="flex flex-wrap items-center justify-between gap-2 border-b border-border pb-2 text-sm">
              <span>
                <span className="font-medium">{t.label}</span>
                {t.label !== t.id && <span className="font-mono text-xs text-muted-foreground"> {t.id}</span>}
              </span>
              <span className="flex items-center gap-3">
                <span>{t.value}</span>
                {t.state && <Badge tone={STATE_TONE[t.state]} variant="outline">{STATE_TEXT[t.state]}</Badge>}
                <Button variant="outline" size="sm" disabled={busy} aria-label={`Remove ${t.label}`}
                  onClick={() => change("/tiles/clear", { name: t.id })}>Remove</Button>
              </span>
            </div>
          ))}
          <form onSubmit={save} className="flex flex-wrap items-end gap-2 text-sm">
            <label className="flex flex-col gap-1">Name
              <Input value={draft.name} onChange={field("name")} placeholder="nas" required />
            </label>
            <label className="flex flex-col gap-1">Value
              <Input value={draft.value} onChange={field("value")} placeholder="up" required />
            </label>
            <label className="flex flex-col gap-1">State
              <select value={draft.state} onChange={field("state")}
                className="h-9 border border-border bg-background px-2 text-foreground">
                <option value="">None</option>
                {data.states.map((s) => <option key={s} value={s}>{STATE_TEXT[s] || s}</option>)}
              </select>
            </label>
            <Button type="submit" size="sm" disabled={busy}>{busy ? "Saving..." : "Set tile"}</Button>
          </form>
          {error && <p role="alert" className="text-sm text-destructive">{error}</p>}
        </div>
      </CardContent>
    </Card>
  );
}

function GadgetsPage() {
  const [data, setData] = useState(null);
  const [waiting, setWaiting] = useState([]);
  const [tiles, setTiles] = useState(null);
  const [failed, setFailed] = useState({});  // why pairing or tiles could not be loaded
  const [error, setError] = useState("");
  const [loading, setLoading] = useState(false);

  const load = useCallback(() => {
    // Only the latest request's answer is shown, should a Refresh ever overlap a poll.
    const request = ++latestRequest;
    setLoading(true);
    const abort = new AbortController();
    activeRequest = abort;
    const timeout = setTimeout(() => abort.abort(), REQUEST_TIMEOUT_MS);
    // The devices are the page; pairing and tiles keep their last answer when they fail, and say so.
    const extra = (path, name, show) => SDK.fetchJSON(apiUrl(path), { signal: abort.signal })
      .then((r) => {
        if (!r || !r.ok) throw new Error((r && r.error) || "Hermes gave no answer");
        if (request === latestRequest) { show(r); setFailed((f) => ({ ...f, [name]: "" })); }
      })
      .catch((e) => {
        if (request === latestRequest)
          setFailed((f) => ({ ...f, [name]: abort.signal.aborted ? TIMED_OUT : errorText(e) }));
      });
    const extras = [extra("/pairing", "pairing", (r) => setWaiting(r.waiting)), extra("/tiles", "tiles", setTiles)];
    return SDK.fetchJSON(devicesUrl(), { signal: abort.signal })
      .then((d) => { if (request === latestRequest) { setData(d); setError(""); } })
      .catch((e) => {
        // The SDK wraps an abort before the response headers in its own error, so ask the signal.
        if (request === latestRequest)
          setError(abort.signal.aborted ? TIMED_OUT : errorText(e));
      })
      .finally(() => Promise.all(extras))
      .finally(() => {
        clearTimeout(timeout);
        if (request === latestRequest) setLoading(false);
      });
  }, []);

  // An approval or tile change can finish after the tab is left: it must not start a load then,
  // which would replace the one a reopened tab is waiting for.
  const mounted = React.useRef(false);
  const changed = useCallback(() => { if (mounted.current) load(); }, [load]);

  useEffect(() => {
    mounted.current = true;
    // The next poll starts REFRESH_MS after this one settles, not on a fixed clock: a response
    // slower than REFRESH_MS is then still shown, rather than replaced by the next request's.
    let timer = null;
    let stopped = false;
    const poll = () => load().finally(() => { if (!stopped) timer = setTimeout(poll, REFRESH_MS); });
    poll();
    return () => {
      // Leaving the tab: no next poll, and the request in flight is cancelled and its answer ignored.
      stopped = true;
      mounted.current = false;
      clearTimeout(timer);
      ++latestRequest;
      if (activeRequest) activeRequest.abort();
    };
  }, [load]);

  const devices = (data && data.devices) || [];
  const online = devices.filter((d) => d.online).length;

  return (
    <div className="flex flex-col gap-4">
      <Pairing waiting={waiting} onChange={changed} />
      <Card>
        <CardHeader>
          <div className="flex items-center justify-between gap-2">
            <CardTitle>Gadgets</CardTitle>
            <Button variant="outline" size="sm" onClick={load} disabled={loading}>Refresh</Button>
          </div>
          {data && (
            <p className="text-sm text-muted-foreground">
              {devices.length} known, {online} online.
            </p>
          )}
        </CardHeader>
        <CardContent>
          <div className="flex flex-col gap-3">
            {error && <p className="text-sm text-destructive">Could not load the devices: {error}</p>}
            {failed.pairing && (
              <p className="text-sm text-destructive">Could not load the gadgets waiting to pair: {failed.pairing}</p>
            )}
            {failed.tiles && <p className="text-sm text-destructive">Could not load the status tiles: {failed.tiles}</p>}
            {data && <GatewayNote gateway={data.gateway} count={devices.length} />}
            {data && !devices.length && (
              <p className="text-sm text-muted-foreground">
                No gadgets have connected yet. Set up a board from the installer, then approve it
                here or with <code>hermes gadget pair</code>.
              </p>
            )}
            {devices.length > 0 && <DeviceTable devices={devices} />}
          </div>
        </CardContent>
      </Card>
      {tiles && <Tiles data={tiles} onChange={changed} />}
    </div>
  );
}

window.__HERMES_PLUGINS__.register("gadget", GadgetsPage);
