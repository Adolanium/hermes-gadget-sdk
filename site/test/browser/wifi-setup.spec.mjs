import fs from "node:fs/promises";
import {test, expect} from "@playwright/test";

const html = await fs.readFile(new URL("../../../firmware/esp32/main/wifi_setup.html", import.meta.url), "utf8");

test("phone setup sends the entered credentials and shows a successful connection", async ({page}) => {
  let posted;
  await page.route("http://192.168.4.1/**", async route => {
    if (route.request().url().endsWith("/api/setup")) {
      if (route.request().method() === "POST") {
        posted = route.request().postDataJSON();
        return route.fulfill({json:{state:"joining",attempt:1}});
      }
      await route.fulfill({json:{nonce:"session-nonce",ssid:"",server:"ws://hermes.local:8765/gadget",attempt:posted ? 1 : 0,state:posted ? "connected" : "ready"}});
    } else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.setViewportSize({width:390,height:844});
  await page.goto("http://192.168.4.1/");
  await page.getByLabel("Wi-Fi network name").fill("Kitchen network");
  await page.getByLabel("Wi-Fi password", {exact:true}).fill("a private password");
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved");
  expect(posted).toEqual({nonce:"session-nonce",ssid:"Kitchen network",password:"a private password",server:"ws://hermes.local:8765/gadget"});
  await expect(page.getByLabel("Wi-Fi password", {exact:true})).toHaveValue("");
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(390);
});

test("phone setup leaves the form available after a failed connection", async ({page}) => {
  let posted = false;
  await page.route("http://192.168.4.1/**", async route => {
    if (route.request().url().endsWith("/api/setup")) {
      if (route.request().method() === "POST") {
        posted = true;
        return route.fulfill({json:{state:"joining",attempt:1}});
      }
      await route.fulfill({json:{nonce:"session-nonce",ssid:"Kitchen",server:"ws://host/gadget",attempt:posted ? 1 : 0,state:posted ? "failed" : "ready"}});
    } else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.goto("http://192.168.4.1/");
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("Previous settings were kept");
  await expect(page.getByRole("button", {name:"Check connection and save"})).toBeEnabled();
});

test("phone setup hides the tailnet section on boards without it", async ({page}) => {
  await page.route("http://192.168.4.1/**", async route => {
    if (route.request().url().endsWith("/api/setup")) await route.fulfill({json:{nonce:"n",ssid:"",server:"",attempt:0,state:"ready"}});
    else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.goto("http://192.168.4.1/");
  await expect(page.getByRole("status")).toContainText("Ready to connect");
  await expect(page.getByLabel("Tailscale auth key")).toBeHidden();
});

test("phone setup sends the tailnet choice and key on a board that can join a tailnet", async ({page}) => {
  let posted;
  await page.route("http://192.168.4.1/**", async route => {
    if (route.request().url().endsWith("/api/setup")) {
      if (route.request().method() === "POST") {
        posted = route.request().postDataJSON();
        return route.fulfill({json:{state:"joining",attempt:1}});
      }
      await route.fulfill({json:{nonce:"n",ssid:"Phone",server:"ws://100.71.189.23:8765/gadget",attempt:posted ? 1 : 0,state:posted ? "connected" : "ready",
                                 tailnet:{on:false,key:true}}});
    } else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.setViewportSize({width:390,height:844});
  await page.goto("http://192.168.4.1/");
  await expect(page.getByText("A key is saved. Leave this empty to keep it.")).toBeVisible();
  await page.getByLabel("Wi-Fi password", {exact:true}).fill("hotspot password");
  await page.getByLabel("Reach Hermes over my Tailscale tailnet").check();
  await page.getByLabel("Tailscale auth key").fill("tskey-auth-kTEST-abcdefghijklmnop");
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved");
  expect(posted).toEqual({nonce:"n",ssid:"Phone",password:"hotspot password",server:"ws://100.71.189.23:8765/gadget",
                          tailnet:true,ts_key:"tskey-auth-kTEST-abcdefghijklmnop"});
  await expect(page.getByLabel("Tailscale auth key")).toHaveValue("");
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(390);
});

test("phone setup sends a Cloudflare Access token once and says that the address is tested", async ({page}) => {
  let posted;
  await page.route("http://192.168.4.1/**", async route => {
    if (route.request().url().endsWith("/api/setup")) {
      if (route.request().method() === "POST") {
        posted = route.request().postDataJSON();
        return route.fulfill({json:{state:"joining",attempt:1}});
      }
      await route.fulfill({json:{nonce:"n",ssid:"Home",server:"wss://gadget.example.com/gadget",cf_access:true,attempt:posted ? 1 : 0,
                                 state:posted ? "connected" : "ready"}});
    } else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.setViewportSize({width:390,height:844});
  await page.goto("http://192.168.4.1/");
  await expect(page.getByLabel("Client Secret")).toBeHidden();
  await page.getByText("The address is behind Cloudflare Access").click();
  await expect(page.getByText("A token is saved for this address. Leave both empty to keep it.")).toBeVisible();
  await expect(page.getByLabel("Client Secret")).toHaveAttribute("type", "password");
  await page.getByLabel("Client ID").fill("0123456789abcdef0123456789abcdef.access");
  await page.getByLabel("Client Secret").fill("cfast_example");
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(390);
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("now tests the Cloudflare address");
  expect(posted).toEqual({nonce:"n",ssid:"Home",password:"",server:"wss://gadget.example.com/gadget",
                          cf_id:"0123456789abcdef0123456789abcdef.access",cf_secret:"cfast_example"});
  await expect(page.getByLabel("Client ID")).toHaveValue("");
  await expect(page.getByLabel("Client Secret")).toHaveValue("");
});

for (const failure of ["failed", "save_failed"])
  test(`a retry after ${failure} sends the Cloudflare Access token again`, async ({page}) => {
    // Without it, the gadget would save the new address over the working one, untested.
    const posted = [];
    await page.route("http://192.168.4.1/**", async route => {
      if (!route.request().url().endsWith("/api/setup")) return route.fulfill({contentType:"text/html",body:html});
      if (route.request().method() === "POST") {
        posted.push(route.request().postDataJSON());
        return route.fulfill({json:{state:"joining",attempt:posted.length}});
      }
      await route.fulfill({json:{nonce:"n",ssid:"Home",server:"ws://192.168.1.20:8765/gadget",cf_access:false,attempt:posted.length,
                                 state:["ready", failure, "connected"][posted.length]}});
    });
    await page.goto("http://192.168.4.1/");
    await page.getByLabel("Hermes gateway address").fill("wss://gadget.example.com/gadget");
    await page.getByText("The address is behind Cloudflare Access").click();
    await page.getByLabel("Client ID").fill("0123456789abcdef0123456789abcdef.access");
    await page.getByLabel("Client Secret").fill("cfast_example");
    const save = page.getByRole("button", {name:"Check connection and save"});
    await save.click();
    await expect(page.getByRole("status")).toContainText(failure === "failed" ? "Could not connect" : "Settings were not saved");
    await save.click();
    await expect(page.getByRole("status")).toContainText("now tests the Cloudflare address");
    expect(posted[1]).toEqual(posted[0]);
    expect(posted[1].cf_secret).toBe("cfast_example");
    await expect(page.getByLabel("Client Secret")).toHaveValue("");
  });

test("phone setup doesn't promise a test on a gadget that has no address to go back to", async ({page}) => {
  let posted = false;
  await page.route("http://192.168.4.1/**", async route => {
    if (!route.request().url().endsWith("/api/setup")) return route.fulfill({contentType:"text/html",body:html});
    if (route.request().method() === "POST") {
      posted = true;
      return route.fulfill({json:{state:"joining",attempt:1}});
    }
    await route.fulfill({json:{nonce:"n",ssid:"Home",server:"",cf_access:false,attempt:posted ? 1 : 0,state:posted ? "connected" : "ready"}});
  });
  await page.goto("http://192.168.4.1/");
  await page.getByLabel("Hermes gateway address").fill("wss://gadget.example.com/gadget");
  await page.getByText("The address is behind Cloudflare Access").click();
  await page.getByLabel("Client ID").fill("0123456789abcdef0123456789abcdef.access");
  await page.getByLabel("Client Secret").fill("cfast_example");
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved");
});

test("a retry can save after a storage failure", async ({page}) => {
  let attempt = 0;
  await page.route("http://192.168.4.1/**", async route => {
    if (!route.request().url().endsWith("/api/setup")) return route.fulfill({contentType:"text/html",body:html});
    if (route.request().method() === "POST") return route.fulfill({json:{state:"joining",attempt:++attempt}});
    const state = ["ready","save_failed","connected"][attempt];
    await route.fulfill({json:{nonce:"n",ssid:"Kitchen",server:"ws://host/gadget",state,attempt}});
  });
  await page.goto("http://192.168.4.1/");
  const save = page.getByRole("button", {name:"Check connection and save"});
  await save.click();
  await expect(page.getByRole("status")).toContainText("Settings were not saved");
  await save.click();
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved");
  expect(attempt).toBe(2);
});

test("another phone's successful retry cannot confirm the first submission", async ({page}) => {
  let submitted = false;
  await page.route("http://192.168.4.1/**", async route => {
    if (!route.request().url().endsWith("/api/setup")) return route.fulfill({contentType:"text/html",body:html});
    if (route.request().method() === "POST") {
      submitted = true;
      return route.fulfill({json:{state:"joining",attempt:1}});
    }
    // Another phone completed attempt 2 while the first phone was disconnected.
    await route.fulfill({json:{nonce:"n",ssid:"Kitchen",server:"ws://host/gadget",
                               state:submitted ? "connected" : "ready",attempt:submitted ? 2 : 0}});
  });
  await page.goto("http://192.168.4.1/");
  const save = page.getByRole("button", {name:"Check connection and save"});
  await save.click();
  await expect(page.getByRole("status")).toContainText("Another setup attempt replaced yours");
  await expect(save).toBeDisabled();
});
