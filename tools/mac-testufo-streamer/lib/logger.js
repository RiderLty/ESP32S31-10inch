'use strict';

const LEVELS = { debug: 10, info: 20, warn: 30, error: 40 };

function stringify(value) {
  if (typeof value === 'string') return value;
  if (value instanceof Error) return value.stack || value.message;
  try {
    return JSON.stringify(value);
  } catch {
    return String(value);
  }
}

class Logger {
  constructor(level = 'info', scope = '') {
    this.level = LEVELS[level] === undefined ? LEVELS.info : LEVELS[level];
    this.scope = scope;
  }

  write(level, args) {
    if (LEVELS[level] < this.level) return;
    const stamp = new Date().toISOString();
    const scope = this.scope ? ` [${this.scope}]` : '';
    const line = `[${stamp}] ${level.toUpperCase().padEnd(5)}${scope}`;
    const out = level === 'error' ? console.error : level === 'warn' ? console.warn : console.log;
    out(line, ...args.map(stringify));
  }

  debug(...args) { this.write('debug', args); }
  info(...args) { this.write('info', args); }
  warn(...args) { this.write('warn', args); }
  error(...args) { this.write('error', args); }

  child(scope) {
    return new Logger(
      Object.keys(LEVELS).find((name) => LEVELS[name] === this.level) || 'info',
      this.scope ? `${this.scope}:${scope}` : scope
    );
  }
}

module.exports = { Logger };
