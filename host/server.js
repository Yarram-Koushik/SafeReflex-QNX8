const http = require('http');
const fs = require('fs');
const path = require('path');
const net = require('net');

const HTTP_PORT = Number(process.env.PORT || 3000);
const QNX_HOST = process.env.QNX_HOST || '127.0.0.1';
const QNX_TELEM_PORT = Number(process.env.QNX_TELEM_PORT || 7777);
const QNX_CTRL_PORT = Number(process.env.QNX_CTRL_PORT || 7778);

const PUBLIC_DIR = path.join(__dirname, 'public');
const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml'
};

const sseClients = new Set();
let qnxConnected = false;
let latestTelemetry = null;
let ctrlSocket = null;

function broadcast(event, data) {
  const payload = `event: ${event}\ndata: ${JSON.stringify(data)}\n\n`;
  for (const res of sseClients) {
    try {
      res.write(payload);
    } catch (_) {
      sseClients.delete(res);
    }
  }
}

function connectTelemetryStream() {
  const sock = new net.Socket();
  let buf = '';

  sock.connect(QNX_TELEM_PORT, QNX_HOST, () => {
    qnxConnected = true;
    console.log(`[cockpit] Connected to QNX telemetry stream ${QNX_HOST}:${QNX_TELEM_PORT}`);
    broadcast('status', { qnxConnected: true });
  });

  sock.on('data', (chunk) => {
    buf += chunk.toString('utf8');
    let nl;
    while ((nl = buf.indexOf('\n')) !== -1) {
      const line = buf.slice(0, nl).trim();
      buf = buf.slice(nl + 1);
      if (!line) continue;
      try {
        latestTelemetry = JSON.parse(line);
        broadcast('telemetry', latestTelemetry);
      } catch (_) {
        // Ignore partial frames
      }
    }
  });

  const handleDrop = () => {
    if (qnxConnected) {
      qnxConnected = false;
      console.log('[cockpit] QNX telemetry disconnected; retrying...');
      broadcast('status', { qnxConnected: false });
    }
    sock.destroy();
    setTimeout(connectTelemetryStream, 1000);
  };

  sock.on('error', () => {});
  sock.on('close', handleDrop);
}

function sendQnxCommand(cmdLine) {
  return new Promise((resolve, reject) => {
    const sendOn = (s) => {
      s.write(cmdLine.trim() + '\n', 'utf8', (err) => {
        if (err) reject(err);
        else resolve();
      });
    };

    if (ctrlSocket && !ctrlSocket.destroyed) {
      sendOn(ctrlSocket);
      return;
    }

    const s = new net.Socket();
    s.setTimeout(1500);
    s.connect(QNX_CTRL_PORT, QNX_HOST, () => {
      ctrlSocket = s;
      sendOn(s);
    });
    s.on('error', (err) => {
      if (ctrlSocket === s) ctrlSocket = null;
      s.destroy();
      reject(err);
    });
    s.on('close', () => {
      if (ctrlSocket === s) ctrlSocket = null;
    });
  });
}

function parseCmdBody(body) {
  switch (body.action) {
    case 'rt':
      return `RT ${body.enabled ? 1 : 0}`;
    case 'storm':
      return `STORM ${body.enabled ? 1 : 0}`;
    case 'patrol':
      return `PATROL ${body.enabled ? 1 : 0}`;
    case 'target':
      return `TARGET ${Number(body.x).toFixed(2)} ${Number(body.y).toFixed(2)}`;
    case 'obstacle':
      return `OBSTACLE ${body.active ? 1 : 0} ${Number(body.x ?? 140).toFixed(2)} ${Number(body.y ?? 22).toFixed(2)} ${Number(body.r ?? 22).toFixed(2)}`;
    case 'spike':
      return `SPIKE ${Number(body.force ?? 0).toFixed(2)}`;
    case 'crash':
      if (!['sensor_rm', 'ai_planner', 'actuator_rm'].includes(body.target)) return null;
      return `CRASH ${body.target}`;
    case 'reset':
      return 'RESET';
    default:
      return null;
  }
}

const server = http.createServer((req, res) => {
  const urlPath = req.url.split('?')[0];

  if (req.method === 'GET' && urlPath === '/events') {
    res.writeHead(200, {
      'Content-Type': 'text/event-stream',
      'Cache-Control': 'no-cache',
      'Connection': 'keep-alive'
    });
    res.write(`event: status\ndata: ${JSON.stringify({ qnxConnected })}\n\n`);
    if (latestTelemetry) {
      res.write(`event: telemetry\ndata: ${JSON.stringify(latestTelemetry)}\n\n`);
    }
    sseClients.add(res);
    req.on('close', () => sseClients.delete(res));
    return;
  }

  if (req.method === 'POST' && urlPath === '/api/cmd') {
    let raw = '';
    req.on('data', (d) => { raw += d; });
    req.on('end', async () => {
      try {
        const body = JSON.parse(raw || '{}');
        const cmdLine = parseCmdBody(body);
        if (!cmdLine) {
          res.writeHead(400, { 'Content-Type': 'application/json' });
          res.end(JSON.stringify({ ok: false, error: 'Invalid command' }));
          return;
        }
        await sendQnxCommand(cmdLine);
        res.writeHead(200, { 'Content-Type': 'application/json' });
        res.end(JSON.stringify({ ok: true, sent: cmdLine }));
      } catch (err) {
        res.writeHead(502, { 'Content-Type': 'application/json' });
        res.end(JSON.stringify({ ok: false, error: err.message }));
      }
    });
    return;
  }

  const rel = urlPath === '/' ? 'index.html' : urlPath.replace(/^\/+/, '');
  const safePath = path.normalize(path.join(PUBLIC_DIR, rel));
  if (!safePath.startsWith(PUBLIC_DIR)) {
    res.writeHead(403);
    res.end('Forbidden');
    return;
  }

  fs.readFile(safePath, (err, content) => {
    if (err) {
      res.writeHead(404);
      res.end('Not found');
      return;
    }
    const ext = path.extname(safePath);
    res.writeHead(200, { 'Content-Type': MIME[ext] || 'application/octet-stream' });
    res.end(content);
  });
});

server.listen(HTTP_PORT, '127.0.0.1', () => {
  console.log(`[cockpit] Mission-Control UI running at http://127.0.0.1:${HTTP_PORT}`);
  connectTelemetryStream();
});
