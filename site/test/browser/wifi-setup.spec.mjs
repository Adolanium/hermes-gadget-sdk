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

// A gadget with saved networks. `posted` collects the requests; the state after each comes from `states`.
async function openList(page, networks, states = ["saved"]) {
  const posted = [];
  await page.route("http://192.168.4.1/**", async route => {
    if (!route.request().url().endsWith("/api/setup")) return route.fulfill({contentType:"text/html",body:html});
    if (route.request().method() === "POST") {
      posted.push(route.request().postDataJSON());
      return route.fulfill({json:{state:"joining",attempt:posted.length}});
    }
    await route.fulfill({json:{nonce:"n",ssid:networks[0].ssid,server:"ws://host/gadget",networks,attempt:posted.length,
                               state:posted.length ? states[posted.length - 1] : "ready"}});
  });
  await page.setViewportSize({width:390,height:844});
  await page.goto("http://192.168.4.1/");
  await expect(page.getByRole("status")).toContainText("Ready to connect");
  return posted;
}
const names = page => page.getByRole("listitem").evaluateAll(rows => rows.map(row => row.firstChild.firstChild.data));

test("phone setup reorders and forgets saved networks without a join or a password", async ({page}) => {
  const posted = await openList(page, [{ssid:"Home",state:"connected",open:false}, {ssid:"Cafe",state:"away",open:true},
                                       {ssid:"Work",state:"passed_over",open:false}]);
  await expect(page.getByRole("listitem").nth(0)).toContainText("Connected, password saved");
  await expect(page.getByRole("listitem").nth(1)).toContainText("Not in range, open network");
  await expect(page.getByRole("button", {name:"Move up Home"})).toBeDisabled();
  await expect(page.getByRole("button", {name:"Move down Work"})).toBeDisabled();
  await page.getByRole("button", {name:"Move up Work"}).click();
  await page.getByRole("button", {name:"Move up Work"}).click();
  await page.getByRole("button", {name:"Forget Cafe"}).click();
  expect(await names(page)).toEqual(["Work", "Home"]);
  await page.getByRole("button", {name:"Save"}).click();
  await expect(page.getByRole("status")).toContainText("Saved. Change more");
  expect(posted).toEqual([{nonce:"n",server:"ws://host/gadget",networks:[{ssid:"Work"},{ssid:"Home"}]}]);
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(390);
});

test("phone setup adds networks last, or first, and joins the one added last", async ({page}) => {
  const posted = await openList(page, [{ssid:"Home",state:"connected",open:false}], ["failed", "connected"]);
  await expect(page.getByRole("button", {name:"Forget Home"})).toBeDisabled();
  const add = async (name, password) => {
    await page.getByLabel("Wi-Fi network name").fill(name);
    await page.getByLabel("Wi-Fi password", {exact:true}).fill(password);
  };
  await add("Work", "work-password");
  await page.getByLabel("Put it first").check();
  await page.getByRole("button", {name:"Add to list"}).click();
  await add("Shaun’s iPhone", "hotspot-password");  // not added by hand: saving includes it
  await page.getByRole("button", {name:"Save"}).click();
  await expect(page.getByRole("status")).toContainText("Previous settings were kept");
  const networks = [{ssid:"Work",password:"work-password"}, {ssid:"Home"}, {ssid:"Shaun’s iPhone",password:"hotspot-password"}];
  expect(posted[0]).toEqual({nonce:"n",server:"ws://host/gadget",networks,ssid:"Shaun’s iPhone"});

  await add("Shaun’s iPhone", "right-password");  // the same name corrects its password
  await page.getByRole("button", {name:"Save"}).click();
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved");
  networks[2].password = "right-password";
  expect(posted[1].networks).toEqual(networks);
});

test("phone setup saves a network that is out of range without joining it, up to five", async ({page}) => {
  const posted = await openList(page, ["A", "B", "C", "D"].map(ssid => ({ssid,state:"unknown",open:false})));
  await page.getByLabel("Join it now to check the password").uncheck();
  await page.getByLabel("Wi-Fi network name").fill("B");  // saved: an empty password keeps it
  await page.getByRole("button", {name:"Add to list"}).click();
  await page.getByLabel("Wi-Fi network name").fill("Open");
  await page.getByRole("button", {name:"Add to list"}).click();
  await page.getByLabel("Wi-Fi network name").fill("Sixth");
  await page.getByRole("button", {name:"Save"}).click();
  await expect(page.getByRole("status")).toContainText("up to five networks");
  expect(posted).toEqual([]);
  await page.getByLabel("Wi-Fi network name").fill("");
  await page.getByRole("button", {name:"Save"}).click();
  await expect(page.getByRole("status")).toContainText("Saved. Change more");
  expect(posted[0]).toEqual({nonce:"n",server:"ws://host/gadget",
                             networks:[{ssid:"A"},{ssid:"B"},{ssid:"C"},{ssid:"D"},{ssid:"Open",password:""}]});
});

test("phone setup never saves what failed to join", async ({page}) => {
  const posted = await openList(page, [{ssid:"Home",state:"away",open:false}], ["failed", "failed", "connected"]);
  const save = async (name, password) => {
    await page.getByLabel("Wi-Fi network name").fill(name);
    await page.getByLabel("Wi-Fi password", {exact:true}).fill(password);
    await page.getByRole("button", {name:"Save"}).click();
  };
  await save("Home", "wrong-password");  // a new password for the saved one
  await expect(page.getByRole("status")).toContainText("Previous settings were kept");
  await expect(page.getByLabel("Wi-Fi network name")).toHaveValue("Home");
  await expect(page.getByLabel("Wi-Fi password", {exact:true})).toHaveValue("");  // the saved one stays
  await expect(page.getByRole("listitem")).toContainText("password saved");
  await save("Ofice", "office-password");  // mistyped
  await expect(page.getByLabel("Wi-Fi network name")).toHaveValue("Ofice");
  expect(await names(page)).toEqual(["Home"]);
  await save("Office", "office-password");
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved");
  expect(posted[2]).toEqual({nonce:"n",server:"ws://host/gadget",networks:[{ssid:"Home"},{ssid:"Office",password:"office-password"}],ssid:"Office"});
});

// Keeps the list as the gadget does: a save without a join leaves setup open with a new nonce.
async function fakeGadget(page, networks) {
  const gadget = {networks, nonce:"n1", attempt:0, state:"ready", passwords:{}, posted:[], joins:() => true, polls:0};
  await page.route("http://192.168.4.1/**", async route => {
    if (!route.request().url().endsWith("/api/setup")) return route.fulfill({contentType:"text/html",body:html});
    if (route.request().method() === "POST") {
      const body = route.request().postDataJSON();
      if (body.nonce !== gadget.nonce) return route.fulfill({status:400,json:{error:"Setup session expired. Reload this page."}});
      gadget.posted.push(body); gadget.pending = body; gadget.state = "joining"; gadget.polls = 1;
      return route.fulfill({json:{state:"joining",attempt:++gadget.attempt}});
    }
    if (gadget.state === "joining" && gadget.polls-- <= 0) gadget.finish();
    await route.fulfill({json:{nonce:gadget.nonce,ssid:gadget.networks[0].ssid,server:"ws://host/gadget",
                               networks:gadget.networks,attempt:gadget.attempt,state:gadget.state}});
  });
  gadget.finish = () => {
    const {networks:list, ssid} = gadget.pending;
    if (ssid && !gadget.joins(ssid)) { gadget.state = "failed"; return; }
    for (const n of list) if (n.password !== undefined) gadget.passwords[n.ssid] = n.password;
    gadget.networks = list.map(n => ({ssid:n.ssid,state:"unknown",open:gadget.passwords[n.ssid] === ""}));
    gadget.state = ssid ? "connected" : "saved";
    if (!ssid) gadget.nonce = "n" + (gadget.posted.length + 1);
  };
  await page.setViewportSize({width:390,height:844});
  await page.goto("http://192.168.4.1/");
  await expect(page.getByRole("status")).toContainText("Ready to connect");
  return gadget;
}
const two = () => [{ssid:"Home",state:"connected",open:false}, {ssid:"Work",state:"away",open:false}];
const add = async (page, name, password) => {
  await page.getByLabel("Wi-Fi network name").fill(name);
  await page.getByLabel("Wi-Fi password", {exact:true}).fill(password);
  await page.getByRole("button", {name:"Add to list"}).click();
};
const save = page => page.getByRole("button", {name:"Save"});

test("phone setup saves, adds and saves again in one session", async ({page}) => {
  const gadget = await fakeGadget(page, two());
  await page.getByLabel("Join it now to check the password").uncheck();
  await add(page, "Phone", "hotspot-password");
  await expect(page.getByRole("status")).toContainText("Not saved yet");
  await expect(page.getByRole("listitem").nth(2)).toContainText("not saved yet");
  await save(page).click();
  await expect(save(page)).toBeDisabled();
  await expect(page.getByRole("button", {name:"Add to list"})).toBeDisabled();  // no edits that the save would lose
  await expect(page.getByRole("status")).toContainText("Saved. Change more");
  await expect(page.getByRole("listitem").nth(2)).toContainText("password saved");
  await expect(save(page)).toBeEnabled();
  if (process.env.WIFI_SETUP_SHOT) await page.screenshot({path:process.env.WIFI_SETUP_SHOT});
  await add(page, "Cafe", "");
  await page.getByRole("button", {name:"Move up Cafe"}).click();
  await save(page).click();
  await expect(page.getByRole("status")).toContainText("Saved. Change more");
  expect(await names(page)).toEqual(["Home", "Work", "Cafe", "Phone"]);
  expect(gadget.posted[1].networks).toEqual([{ssid:"Home"},{ssid:"Work"},{ssid:"Cafe",password:""},{ssid:"Phone"}]);
  expect(gadget.passwords).toEqual({Phone:"hotspot-password",Cafe:""});
});

test("phone setup reorders after a save, and a reload shows what was saved", async ({page}) => {
  const gadget = await fakeGadget(page, two());
  for (const [button, order] of [["Move up Work", ["Work", "Home"]], ["Move up Home", ["Home", "Work"]]]) {
    await page.getByRole("button", {name:button}).click();
    await expect(page.getByRole("status")).toContainText("Not saved yet");
    await save(page).click();
    await expect(page.getByRole("status")).toContainText("Saved. Change more");
    expect(gadget.networks.map(n => n.ssid)).toEqual(order);
  }
  await page.getByRole("button", {name:"Forget Home"}).click();  // not saved
  await page.reload();
  await expect(page.getByRole("status")).toContainText("Ready to connect");
  expect(await names(page)).toEqual(["Home", "Work"]);
  await expect(save(page)).toBeEnabled();
});

test("phone setup keeps the good password when a failed join is followed by a save of the list", async ({page}) => {
  const gadget = await fakeGadget(page, two());
  gadget.joins = () => false;
  await add(page, "Home", "wrong-password");
  await save(page).click();
  await expect(page.getByRole("status")).toContainText("Previous settings were kept", {timeout:10000});
  await expect(page.getByLabel("Wi-Fi password", {exact:true})).toHaveValue("");
  await page.getByLabel("Join it now to check the password").uncheck();
  await page.getByRole("button", {name:"Move up Work"}).click();
  await save(page).click();
  await expect(page.getByRole("status")).toContainText("Saved. Change more");
  expect(gadget.posted[1].networks).toEqual([{ssid:"Work"},{ssid:"Home"}]);
  expect(gadget.passwords).toEqual({});
});

test("phone setup checks a new password even when the network added after it is forgotten", async ({page}) => {
  const gadget = await fakeGadget(page, two());
  await add(page, "Home", "new-password");
  await add(page, "Office", "office-password");
  await page.getByRole("button", {name:"Forget Office"}).click();
  await save(page).click();
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved", {timeout:10000});
  expect(gadget.posted[0]).toMatchObject({networks:[{ssid:"Home",password:"new-password"},{ssid:"Work"}],ssid:"Home"});
});

test("phone setup doesn't save over what another phone saved in between", async ({page}) => {
  const gadget = await fakeGadget(page, two());
  gadget.networks = [{ssid:"Other",state:"unknown",open:false}]; gadget.nonce = "other"; gadget.attempt = 1; gadget.state = "saved";
  await page.getByRole("button", {name:"Move up Work"}).click();
  await save(page).click();
  await expect(page.getByRole("status")).toContainText("Reload this page");
  expect(gadget.posted).toEqual([]);
});

test("phone setup keeps Save and its message in view, below the fields", async ({page}) => {
  await fakeGadget(page, two());
  await page.setViewportSize({width:320,height:568});
  await page.evaluate(() => scrollTo(0, 0));
  await expect(save(page)).toBeInViewport({ratio:1});
  await expect(page.getByRole("status")).toBeInViewport({ratio:1});
  for (const label of ["Wi-Fi network name", "Hermes gateway address"]) {
    const field = page.getByLabel(label);
    await field.focus();
    const [a, b] = [await field.boundingBox(), await save(page).boundingBox()];
    expect(a.y + a.height).toBeLessThanOrEqual(b.y);
  }
});

test("phone setup shows a network name as text", async ({page}) => {
  const ssid = `<img src=x onerror="x()">&amp;`;
  await openList(page, [{ssid,state:"in_range",open:false}, {ssid:"M".repeat(32),state:"away",open:false}]);
  expect((await names(page))[0]).toBe(ssid);
  await expect(page.locator("img")).toHaveCount(0);
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(390);
});
