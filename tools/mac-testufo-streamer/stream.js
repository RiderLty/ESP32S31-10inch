'use strict';

const puppeteer = require('puppeteer');
const config = require('./config');
const { Logger } = require('./lib/logger');
const { Stats } = require('./lib/stats');
const { isJpeg, jpegInfo } = require('./lib/jpeg');
const { createTransport } = require('./transports');

const log = new Logger(config.logLevel, 'main');
const stats = new Stats();

let shuttingDown = false;
let activeSession = null;
let transport = null;
let forceExitTimer = null;
let wakeShutdown = () => {};
const shutdownSignal = new Promise((resolve) => { wakeShutdown = resolve; });

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

function withTimeout(promise, ms, label) {
  let timer;
  return Promise.race([
    Promise.resolve(promise).finally(() => clearTimeout(timer)),
    new Promise((_, reject) => {
      timer = setTimeout(() => reject(new Error(`${label} timed out after ${ms} ms`)), ms);
    })
  ]);
}

function validateConfig() {
  let pageUrl;
  try {
    pageUrl = new URL(config.pageUrl);
  } catch {
    throw new Error(`[config] PAGE_URL is not a valid URL: ${config.pageUrl}`);
  }
  if (pageUrl.protocol !== 'http:' && pageUrl.protocol !== 'https:') {
    throw new Error('[config] PAGE_URL must start with http:// or https://');
  }
  try {
    new RegExp(config.startTextPattern, 'i');
  } catch {
    throw new Error(`[config] START_TEXT_PATTERN is not a valid regular expression: ${config.startTextPattern}`);
  }

  const needsTarget = ['tcp', 'udp-raw', 'udp-fragment'].includes(config.transport);
  const needsRtspTarget = config.transport === 'rtsp' && !config.rtspUrl;
  if (needsTarget || needsRtspTarget) {
    if (!config.targetHost || config.targetHost === 'RECEIVER_IP') {
      throw new Error(
        '[config] TARGET_HOST is still the placeholder RECEIVER_IP.\n' +
        '         Edit .env and replace RECEIVER_IP with the receiver LAN IP.'
      );
    }
    if (!config.targetPort) {
      throw new Error(
        '[config] TARGET_PORT is still the placeholder RECEIVER_PORT.\n' +
        '         Edit .env and replace RECEIVER_PORT with the receiver UDP/TCP port.'
      );
    }
  }

  if (config.transport === 'rtsp') {
    if (!config.rtspUrl) {
      config.rtspUrl = `rtsp://${config.targetHost}:${config.targetPort}${config.rtspPath}`;
    }
    let rtspUrl;
    try {
      rtspUrl = new URL(config.rtspUrl);
    } catch {
      throw new Error(`[config] RTSP_URL is not a valid URL: ${config.rtspUrl}`);
    }
    if (rtspUrl.protocol !== 'rtsp:') {
      throw new Error('[config] RTSP_URL must start with rtsp://');
    }
  }

  if (config.transport === 'udp-raw' && config.jpegQuality > 75) {
    log.warn(
      'udp-raw with JPEG_QUALITY > 75 may exceed the 65507-byte UDP limit at ' +
      `${config.viewportWidth}x${config.viewportHeight}; tcp or udp-fragment is safer`
    );
  }
}

function logStartup() {
  let target = 'server mode';
  if (['tcp', 'udp-raw', 'udp-fragment'].includes(config.transport)) {
    target = `${config.targetHost}:${config.targetPort}`;
  } else if (config.transport === 'rtsp') {
    target = config.targetPort ? `${config.targetHost}:${config.targetPort}` : 'RTSP_URL';
  }
  log.info(
    `starting transport=${config.transport} target=${target} ` +
    `viewport=${config.viewportWidth}x${config.viewportHeight} ` +
    `target=${config.targetFps} fps jpeg_q=${config.jpegQuality} ` +
    `page=${config.pageUrl}`
  );
}

function installSignalHandlers() {
  const handler = (signal) => {
    if (shuttingDown) {
      log.warn(`${signal} received again; forcing exit`);
      process.exit(1);
    }
    shuttingDown = true;
    log.info(`${signal} received; shutting down gracefully`);
    wakeShutdown();
    forceExitTimer = setTimeout(() => {
      log.error('graceful shutdown timed out; forcing exit');
      process.exit(1);
    }, 12000);
    forceExitTimer.unref?.();
    if (activeSession) activeSession.abort(new Error(`received ${signal}`));
  };

  process.on('SIGINT', handler);
  process.on('SIGTERM', handler);
  process.on('uncaughtException', (err) => {
    log.error('uncaught exception', err);
    process.exit(1);
  });
  process.on('unhandledRejection', (err) => {
    log.error('unhandled rejection', err);
    process.exit(1);
  });
}

/**
 * Non-headless windows: Chrome sizes the outer window, so the content area is
 * ~70 px shorter than --window-size.  Measure the difference once, grow the
 * window by exactly that much, then keep the content area pinned with
 * setViewport() so the CDP screencast is exactly VIEWPORT_WIDTH x HEIGHT.
 * The window can still be resized/moved by the user; the content size is kept.
 */
async function pinWindowedViewport(page) {
  // Let the window manager apply --window-size before measuring.
  await sleep(600);
  try {
    await page.setViewport(null);
  } catch { /* ignore */ }

  const measure = async () => {
    const cdp = await page.createCDPSession();
    try {
      const { windowId, bounds } = await cdp.send('Browser.getWindowForTarget');
      const inner = await page.evaluate(() => ({
        w: window.innerWidth,
        h: window.innerHeight
      }));
      return { cdp, windowId, bounds, inner };
    } catch (err) {
      await cdp.detach().catch(() => {});
      throw err;
    }
  };

  try {
    const { cdp, windowId, bounds, inner } = await measure();
    try {
      const dx = Math.max(0, config.viewportWidth - inner.w);
      const dy = Math.max(0, config.viewportHeight - inner.h);
      if (dx > 0 || dy > 0) {
        await cdp.send('Browser.setWindowBounds', {
          windowId,
          bounds: {
            left: config.windowX,
            top: config.windowY,
            width: (bounds.width || config.viewportWidth) + dx,
            height: (bounds.height || config.viewportHeight) + dy,
            windowState: 'normal'
          }
        });
        await sleep(300);
      }
      const inner2 = await page.evaluate(() => ({
        w: window.innerWidth,
        h: window.innerHeight
      }));
      log.info(
        `windowed viewport: browser chrome ${dx}x${dy} px, content ` +
        `${inner.w}x${inner.h} -> ${inner2.w}x${inner2.h}`
      );
    } finally {
      await cdp.detach().catch(() => {});
    }
  } catch (err) {
    log.warn(`could not size the browser window: ${err.message}`);
  }

  // Pin the content area; on a windowed page this does not resize the window.
  await page.setViewport({
    width: config.viewportWidth,
    height: config.viewportHeight,
    deviceScaleFactor: 1
  });
}

async function closeBrowser(browser) {  if (!browser) return;
  const proc = browser.process?.();
  try {
    await withTimeout(browser.close(), 5000, 'browser.close');
  } catch (err) {
    log.warn(`browser.close failed: ${err.message}`);
    try { proc?.kill('SIGKILL'); } catch { /* ignore */ }
  }
  if (proc && proc.exitCode === null && !proc.killed) {
    try { proc.kill('SIGKILL'); } catch { /* ignore */ }
  }
}

async function clickStartIfPresent(page) {
  if (!config.autoClickStart) {
    log.info('AUTO_CLICK_START=false; not clicking any start control');
    return;
  }

  const selectors = config.startSelectors;
  for (let attempt = 0; attempt < 3; attempt += 1) {
    if (shuttingDown) throw new Error('shutdown requested');
    let clicked = null;
    try {
      clicked = await withTimeout(page.evaluate(({ selectorList, patternSource }) => {
        const re = new RegExp(patternSource, 'i');
        const elements = new Set();
        for (const selector of selectorList) {
          try {
            document.querySelectorAll(selector).forEach((el) => elements.add(el));
          } catch { /* invalid selector: ignore */ }
        }

        const visible = (el) => {
          const style = window.getComputedStyle(el);
          if (style.display === 'none' || style.visibility === 'hidden' || style.pointerEvents === 'none') {
            return false;
          }
          const rect = el.getBoundingClientRect();
          return rect.width > 2 && rect.height > 2;
        };

        for (const el of elements) {
          if (!visible(el)) continue;
          const text = (el.innerText || el.value || el.getAttribute('aria-label') || '')
            .replace(/\s+/g, ' ')
            .trim();
          if (!re.test(text)) continue;
          try {
            el.click();
            return { tag: el.tagName, text };
          } catch { /* try the next element */ }
        }
        return null;
      }, { selectorList: selectors, patternSource: config.startTextPattern }), 10000, 'auto-start click');
    } catch (err) {
      log.warn(`auto-start click attempt failed: ${err.message}`);
      return;
    }

    if (clicked) {
      log.info(`clicked start control <${clicked.tag}> "${clicked.text}"`);
      await sleep(1200);
      return;
    }
    await sleep(700);
  }

  const title = await page.title().catch(() => '');
  if (/ufo\s*test/i.test(title)) {
    log.info('no Start control needed; TestUFO starts its animation automatically');
  } else {
    log.warn(
      'no Start/开始 control matched. The page may need manual interaction. ' +
      'Set START_SELECTORS and START_TEXT_PATTERN in .env, or set AUTO_CLICK_START=false.'
    );
  }
}

async function runBrowserSession() {
  let browser = null;
  let page = null;
  let client = null;
  let pacerTimer = null;
  let watchdogTimer = null;
  let watchdogBusy = false;
  let settled = false;
  let rejectDone = null;
  let latest = null;
  let ackSessionId = null;
  let sending = false;
  let frameSequence = 0;
  let firstFrame = true;
  let lastOversizeLogAt = 0;

  const done = new Promise((_, reject) => { rejectDone = reject; });
  done.catch(() => {}); // the await below still observes the rejection

  const fail = (err) => {
    if (settled) return;
    settled = true;
    rejectDone(err);
  };

  const session = {
    abort: (err) => {
      fail(err);
      if (browser) closeBrowser(browser).catch(() => {});
    }
  };
  activeSession = session;

  const ack = (sessionId) => {
    if (!client || sessionId === null || sessionId === undefined) return;
    client.send('Page.screencastFrameAck', { sessionId }).catch((err) => {
      if (!settled) log.debug(`screencast ACK failed: ${err.message}`);
    });
  };

  const consumeAck = () => {
    if (ackSessionId !== null) {
      const id = ackSessionId;
      ackSessionId = null;
      ack(id);
    }
  };

  const processTick = () => {
    if (!latest) return;

    if (sending) {
      // The transport is still busy with the previous frame. Keep the newest
      // frame, drop the held one and ACK it so the browser can keep painting.
      const dropped = latest;
      latest = null;
      consumeAck();
      stats.recordDropped('pacer-busy', dropped.jpeg.length);
      return;
    }

    const frame = latest;
    latest = null;
    // Delayed ACK: the frame is acknowledged only when the pacer actually
    // consumes it (or drops it). This is what limits screencast to ~TARGET_FPS.
    consumeAck();

    if (frame.jpeg.length > transport.maxFrameBytes) {
      stats.recordDropped('oversize', frame.jpeg.length);
      const now = Date.now();
      if (now - lastOversizeLogAt > 5000) {
        lastOversizeLogAt = now;
        log.warn(
          `frame is ${frame.jpeg.length} bytes, above transport limit ` +
          `${transport.maxFrameBytes}; dropped. Lower JPEG_QUALITY or switch transport.`
        );
      }
      return;
    }

    sending = true;
    const sequence = frame.sequence;
    const sendPromise = Promise.resolve()
      .then(() => transport.sendFrame(frame.jpeg, {
        sequence,
        capturedAt: frame.capturedAt
      }));
    withTimeout(sendPromise, 5000, 'transport send')
      .then((accepted) => {
        if (accepted && config.logFrameInfo) {
          log.info(`sent frame seq=${sequence} ${(frame.jpeg.length / 1024).toFixed(1)} KB`);
        }
      })
      .catch((err) => {
        stats.recordError();
        log.warn(`transport send error: ${err.message}`);
      })
      .finally(() => {
        sending = false;
      });
  };

  const scheduleTick = () => {
    if (settled) return;
    const interval = 1000 / config.targetFps;
    const delay = Math.max(0, nextTick - performance.now());
    pacerTimer = setTimeout(() => {
      pacerTimer = null;
      if (settled) return;
      const now = performance.now();
      nextTick += interval;
      // If the event loop was blocked, skip missed slots instead of bursting.
      if (nextTick < now) nextTick = now + interval;
      processTick();
      scheduleTick();
    }, delay);
  };

  let nextTick = performance.now() + 1000 / config.targetFps;

  const startWatchdog = () => {
    stats.lastCapturedAt = Date.now();
    watchdogTimer = setInterval(async () => {
      if (settled || watchdogBusy) return;
      watchdogBusy = true;
      try {
        const idleMs = Date.now() - (stats.lastCapturedAt || Date.now());
        if (idleMs > config.watchdogTimeoutMs) {
          throw new Error(`no screencast frame for ${idleMs} ms`);
        }
        const state = await withTimeout(page.evaluate(() => ({
          ready: document.readyState,
          hidden: document.hidden,
          visibility: document.visibilityState,
          href: location.href,
          title: document.title
        })), 5000, 'page health check');
        if (state.hidden) {
          log.warn('page reports document.hidden=true; capture may be throttled (window minimised or occluded)');
        }
      } catch (err) {
        fail(new Error(`watchdog: ${err.message}`));
      } finally {
        watchdogBusy = false;
      }
    }, config.watchdogCheckMs);
  };

  let windowedViewport = false;
  try {
    const args = [
      '--no-sandbox',
      '--disable-setuid-sandbox',
      '--disable-dev-shm-usage',
      '--no-first-run',
      '--no-default-browser-check',
      '--disable-background-timer-throttling',
      '--disable-backgrounding-occluded-windows',
      '--disable-renderer-backgrounding',
      '--disable-features=CalculateNativeWinOcclusion,TranslateUI',
      '--disable-ipc-flooding-protection',
      '--disable-session-crashed-bubble',
      '--disable-component-update',
      '--disable-notifications',
      '--mute-audio',
      '--hide-scrollbars',
      '--autoplay-policy=no-user-gesture-required',
      `--window-size=${config.viewportWidth},${config.viewportHeight}`,
      `--window-position=${config.windowX},${config.windowY}`,
      '--force-device-scale-factor=1',
      ...config.browserExtraArgs
    ];

    const launchOptions = {
      headless: config.headless,
      defaultViewport: {
        width: config.viewportWidth,
        height: config.viewportHeight,
        deviceScaleFactor: 1
      },
      args,
      ignoreHTTPSErrors: true,
      protocolTimeout: 180000,
      timeout: 60000
    };
    // Keep the content area exactly VIEWPORT_WIDTH x VIEWPORT_HEIGHT.  In a
    // windowed (non-headless) browser Chrome sizes the *window*, so with the
    // default "auto" setViewport() call the content area would be ~70 px
    // shorter and the screencast would come out 1280x730.  Measure the chrome
    // once, then pin the window so the viewport stays exact.
    if (config.headless) {
      launchOptions.defaultViewport = {
        width: config.viewportWidth,
        height: config.viewportHeight,
        deviceScaleFactor: 1
      };
    } else {
      windowedViewport = true;
    }
    if (config.remoteDebugPort > 0) {
      launchOptions.args.push(`--remote-debugging-port=${config.remoteDebugPort}`);
      log.info(`remote debugging: http://127.0.0.1:${config.remoteDebugPort}`);
    }
    if (config.chromeExecutablePath) launchOptions.executablePath = config.chromeExecutablePath;
    if (config.userDataDir) launchOptions.userDataDir = config.userDataDir;

    log.info(`launching Chromium (headless=${config.headless}${config.keepBrowserOpen ? ', stays open on exit' : ''})`);
    browser = await puppeteer.launch(launchOptions);
    if (settled || shuttingDown) throw new Error('shutdown requested during browser launch');
    log.info(`browser ready${browser.process()?.pid ? ` (pid ${browser.process().pid})` : ''}`);

    browser.on('disconnected', () => fail(new Error('browser disconnected')));

    const pages = await browser.pages();
    page = pages[0] || await browser.newPage();
    if (settled || shuttingDown) throw new Error('shutdown requested during page setup');

    if (windowedViewport) {
      await pinWindowedViewport(page);
    } else {
      await page.setViewport({
        width: config.viewportWidth,
        height: config.viewportHeight,
        deviceScaleFactor: 1
      });
    }
    page.setDefaultTimeout(config.pageLoadTimeoutMs);
    page.setDefaultNavigationTimeout(config.pageLoadTimeoutMs);
    await page.emulateMediaFeatures([
      { name: 'prefers-reduced-motion', value: 'no-preference' }
    ]).catch(() => {});

    page.on('error', (err) => fail(new Error(`page crashed: ${err.message}`)));
    page.on('close', () => fail(new Error('page closed')));
    page.on('pageerror', (err) => log.warn(`page error: ${err.message}`));
    page.on('dialog', (dialog) => dialog.dismiss().catch(() => {}));
    page.on('console', (msg) => {
      if (msg.type() === 'error') log.warn(`page console: ${msg.text()}`);
      else log.debug(`page console: ${msg.text()}`);
    });

    log.info(`opening ${config.pageUrl}`);
    const response = await page.goto(config.pageUrl, {
      waitUntil: 'domcontentloaded',
      timeout: config.pageLoadTimeoutMs
    });
    if (response && !response.ok()) {
      log.warn(`page returned HTTP ${response.status()}`);
    }
    if (settled || shuttingDown) throw new Error('shutdown requested while loading the page');

    await page.bringToFront().catch(() => {});
    const title = await page.title().catch(() => '');
    log.info(`page loaded: ${title || '(no title)'}`);

    await page.waitForSelector('canvas', { timeout: 12000 }).catch(() => {
      log.warn('no canvas found after 12s; continuing (the page may use a different render surface)');
    });
    await sleep(800);
    await clickStartIfPresent(page);

    client = await page.createCDPSession();
    client.on('disconnected', () => fail(new Error('CDP session disconnected')));
    client.on('Page.screencastFrame', (event) => {
      if (settled) {
        ack(event.sessionId);
        return;
      }

      let jpeg;
      try {
        jpeg = Buffer.from(event.data, 'base64');
      } catch {
        ack(event.sessionId);
        stats.recordDropped('bad-base64');
        return;
      }
      if (!jpeg.length) {
        ack(event.sessionId);
        stats.recordDropped('empty-frame');
        return;
      }

      stats.recordCaptured(jpeg.length);
      frameSequence += 1;

      if (firstFrame) {
        firstFrame = false;
        const info = jpegInfo(jpeg);
        log.info(
          `first frame: ${(jpeg.length / 1024).toFixed(1)} KB` +
          (info ? `, ${info.width}x${info.height}, ${info.components} components` : ', dimensions unknown')
        );
        if (!isJpeg(jpeg)) {
          log.warn('first screencast frame does not look like a complete JPEG (SOI/EOI)');
        }
        if (info && (info.width !== config.viewportWidth || info.height !== config.viewportHeight)) {
          log.warn(
            `frame is ${info.width}x${info.height}, expected ` +
            `${config.viewportWidth}x${config.viewportHeight}; receiver may still accept it`
          );
        }
      }

      // Normally only one screencast frame is in flight. If Chromium sends
      // another before the pacer consumed the previous one, ACK the superseded
      // frame so the capture side never deadlocks.
      if (latest) {
        stats.recordDropped('pacer-superseded', latest.jpeg.length);
      }
      if (ackSessionId !== null) ack(ackSessionId);
      ackSessionId = event.sessionId;
      latest = {
        jpeg,
        sequence: frameSequence,
        capturedAt: Date.now(),
        metadata: event.metadata
      };
    });
    client.on('Page.screencastVisibilityChanged', (event) => {
      log.info(`screencast visibility changed: visible=${event.visible}`);
    });

    await client.send('Page.enable');
    await client.send('Page.startScreencast', {
      format: 'jpeg',
      quality: config.jpegQuality,
      maxWidth: config.viewportWidth,
      maxHeight: config.viewportHeight,
      everyNthFrame: 1
    });
    log.info(
      `CDP screencast started: ${config.viewportWidth}x${config.viewportHeight} ` +
      `JPEG q=${config.jpegQuality}, pacer target=${config.targetFps} fps`
    );

    startWatchdog();
    scheduleTick();
    await done;
  } finally {
    settled = true;
    clearTimeout(pacerTimer);
    clearInterval(watchdogTimer);
    pacerTimer = null;
    watchdogTimer = null;

    if (ackSessionId !== null) {
      ack(ackSessionId);
      ackSessionId = null;
    }
    if (latest) {
      stats.recordDropped('shutdown-held', latest.jpeg.length);
      latest = null;
    }
    if (client) {
      try {
        await withTimeout(client.send('Page.stopScreencast'), 2000, 'Page.stopScreencast');
      } catch { /* browser may already be gone */ }
      try { await client.detach(); } catch { /* ignore */ }
      client = null;
    }

    if (config.keepBrowserOpen && shuttingDown && browser) {
      // Leave the window to the user: it keeps running as a normal browser
      // (and stays reachable via REMOTE_DEBUG_PORT if one was configured).
      try { await browser.disconnect(); } catch { /* ignore */ }
      log.info('browser left open (KEEP_BROWSER_OPEN=true)');
    } else {
      await closeBrowser(browser);
    }
    browser = null;
    activeSession = null;
    log.info('browser session cleaned up');
  }
}

async function main() {
  validateConfig();
  installSignalHandlers();
  logStartup();

  transport = createTransport(config, log, stats);
  await transport.start();

  const statsTimer = setInterval(() => {
    log.info(Stats.format(stats.snapshot()));
  }, config.statsIntervalMs);

  let restartDelay = config.restartDelayMs;
  while (!shuttingDown) {
    const startedAt = Date.now();
    try {
      await runBrowserSession();
      if (!shuttingDown) log.warn('browser session ended without an error');
    } catch (err) {
      if (!shuttingDown) log.error(`browser session failed: ${err.message}`);
    }

    if (shuttingDown) break;
    if (Date.now() - startedAt > 60000) restartDelay = config.restartDelayMs;
    log.warn(`restarting browser in ${restartDelay} ms`);
    await Promise.race([sleep(restartDelay), shutdownSignal]);
    restartDelay = Math.min(restartDelay * 2, config.maxRestartDelayMs);
  }

  clearInterval(statsTimer);
  log.info(`final: ${Stats.format(stats.snapshot())}`);
  if (transport) {
    try { await transport.stop(); } catch (err) { log.warn(`transport stop failed: ${err.message}`); }
  }
  if (forceExitTimer) clearTimeout(forceExitTimer);
  log.info('stopped');
  process.exit(0);
}

main().catch((err) => {
  log.error('fatal', err);
  if (transport) {
    transport.stop().catch(() => {}).finally(() => process.exit(1));
  } else {
    process.exit(1);
  }
});
