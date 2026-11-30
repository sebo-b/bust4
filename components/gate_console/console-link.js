// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// A "Gate Console" link on the stock web_server page. It only adds one fixed element to the document body, so a
// change in the page's own layout cannot break it. To combine it with your own js_include, paste these lines there.
(() => {
  const a = document.createElement("a");
  a.href = "/console/";
  a.textContent = "Gate Console";
  a.style.cssText = "position:fixed;right:12px;bottom:12px;z-index:9999;padding:6px 12px;border-radius:6px;" +
    "background:#1565c0;color:#fff;font:14px sans-serif;text-decoration:none";
  const add = () => document.body && document.body.append(a);
  document.readyState === "loading" ? addEventListener("DOMContentLoaded", add) : add();
})();
