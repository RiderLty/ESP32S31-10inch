'use strict';

module.exports = {
  apps: [
    {
      name: 'testufo-streamer',
      cwd: __dirname,
      script: 'stream.js',
      instances: 1,
      exec_mode: 'fork',
      autorestart: true,
      watch: false,
      max_memory_restart: '1G',
      max_restarts: 1000,
      restart_delay: 3000,
      kill_timeout: 15000,
      time: true,
      merge_logs: true,
      out_file: './logs/out.log',
      error_file: './logs/error.log',
      env: {
        NODE_ENV: 'production'
      }
    }
  ]
};
