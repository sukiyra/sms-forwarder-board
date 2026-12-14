/*
 * 本地 UI 预览用的模拟设备 API。
 * 由 tools/webui/build.py 内联进 index.html，拦截页面里的 fetch，返回与固件一致的 JSON 结构，
 * 不需要连接真实设备即可浏览全部页面。不会被编译进固件。
 *
 * 场景切换：index.html?s=normal | ap | login
 *   normal  正常联网、值守中
 *   ap      断电后路由器未就绪，设备处于配置热点并在后台自动重连
 *   login   未登录状态，展示登录页
 */
(function () {
  'use strict';
  var params = new URLSearchParams(location.search);
  var scenario = params.get('s') || 'normal';
  var bootAt = Date.now();
  var store = window.sessionStorage;
  var AUTH_KEY = 'mockAuth:' + scenario;

  function json(status, body) {
    return new Response(JSON.stringify(body), {
      status: status,
      headers: { 'Content-Type': 'application/json' }
    });
  }
  function nowSec() { return Math.floor(Date.now() / 1000); }
  function authed() {
    if (scenario !== 'login') return true;
    try { return store.getItem(AUTH_KEY) === '1'; } catch (_) { return false; }
  }

  var messages = [
    { id: 18, sender: '10086', receiver: '主卡 · 中国移动', body: '【中国移动】您本月套餐剩余通用流量 18.6GB，语音 312 分钟。回复 CXLL 查询明细。', receivedAt: nowSec() - 240, read: false, complete: true },
    { id: 17, sender: '95588', receiver: '主卡 · 中国移动', body: '【工商银行】您尾号 6411 的卡于 11-30 09:42 消费人民币 51.25 元，余额 3,208.40 元。', receivedAt: nowSec() - 3600, read: false, complete: true },
    { id: 16, sender: '106902', receiver: '主卡 · 中国移动', body: '【GitHub】Your authentication code is 482913. It expires in 10 minutes.', receivedAt: nowSec() - 3 * 3600, read: true, complete: true },
    { id: 15, sender: '+8613912345678', receiver: '主卡 · 中国移动', body: '晚上七点楼下见，记得带上周说的那本书。', receivedAt: nowSec() - 26 * 3600, read: true, complete: true },
    { id: 14, sender: '10010', receiver: '主卡 · 中国移动', body: '【顺丰速运】您的快件 SF1428****3361 已到达小区北门丰巢柜，取件码 6631。', receivedAt: nowSec() - 50 * 3600, read: true, complete: true },
    { id: 13, sender: '1069012', receiver: '主卡 · 中国移动', body: '【美团】验证码 7720，用于登录，5 分钟内有效，请勿泄露。', receivedAt: nowSec() - 4 * 86400, read: true, complete: true }
  ];

  function retryState() {
    // 模拟后台重连节奏：等待 → 扫描 → 等待……
    var t = Math.floor((Date.now() - bootAt) / 1000) % 34;
    if (t < 28) return { active: true, state: 'waiting', ssid: '', nextInSec: 28 - t, rounds: 6 + Math.floor((Date.now() - bootAt) / 34000), ip: '' };
    if (t < 31) return { active: true, state: 'scanning', ssid: '', nextInSec: 0, rounds: 7, ip: '' };
    return { active: true, state: 'connecting', ssid: 'Home-WiFi', nextInSec: 0, rounds: 7, ip: '' };
  }

  function wifiStatus() {
    if (scenario === 'ap') {
      return { connected: false, ssid: '', rssi: 0, ip: '0.0.0.0', apMode: true, retry: retryState() };
    }
    var jitter = Math.round(Math.sin(Date.now() / 7000) * 3);
    return { connected: true, ssid: 'Home-WiFi', rssi: -54 + jitter, ip: '192.168.1.88', apMode: false,
             retry: { active: false, state: 'off', ssid: '', nextInSec: 0, rounds: 0, ip: '' } };
  }

  function status() {
    var unread = messages.filter(function (m) { return !m.read; }).length;
    var rsrp = -87 + Math.round(Math.sin(Date.now() / 9000) * 4);
    return {
      ok: true, firmware: 'v2.5.0-preview', uptime: 273912 + Math.floor((Date.now() - bootAt) / 1000),
      heap: 148204, epoch: nowSec(), wifi: wifiStatus(),
      health: { state: 'healthy', heapTotal: 327680, heapFree: 148204, heapMin: 121880, heapLargest: 102388,
        heapUsedPercent: 55, fragmentationPercent: 31, partitionLayoutCompatible: true, otaPartitionSize: 1966080,
        expectedOtaPartitionSize: 1966080, storageReady: true, storageTotal: 196608, storageUsed: 41210,
        storageUsedPercent: 21, resetReason: scenario === 'ap' ? 'power_on' : 'software' },
      modem: { ready: true, model: 'ML307R-DC', family: 'ML307R', supported: true, firmware: 'ML307R_V1.2',
        smsDelivery: 'cmt', operator: '中国移动', busy: false, plmn: '46000', act: 7, actName: '4G · LTE',
        registration: '已注册', rsrp: rsrp, rsrq: -9.5,
        signal: { known: true, metric: 'RSRP', dbm: rsrp, raw: 53, rsrq: -9.5, updatedAt: Date.now(), ageMs: 1200 } },
      sim: { state: 'ready', known: true, present: true, ready: true, smsReady: true, phoneNumber: '+86 138 0013 8000', phoneSource: 'sim',
        homePlmn: '46000', registrationCode: 1, roaming: false, iccidTail: '204417', mode: 'physical',
        esimSupported: false, message: '', generation: 3, changedAt: 1200, profile: '', name: '', profileName: '' },
      sms: { ready: true, available: true, carrierSupport: 'supported', message: '', stored: messages.length,
        unread: unread, capacity: 50 },
      push: { enabled: 3 }, job: {}, outboundSms: { state: 'idle', busy: false }
    };
  }

  function channel(enabled, type, name, url, key1) {
    return { enabled: enabled, type: type, name: name, url: url || '', key1: key1 || '', key2: '', urlSet: !!url,
      key1Set: !!key1, key2Set: false, urlConfigured: !!url, key1Configured: !!key1, key2Configured: false, customBody: '' };
  }

  // Notification body format; mirrors pushprotocol::renderTextTemplate in the firmware.
  var notifyTemplate = '';
  function visible(text) { return /[^ \t\n\v\f\r]/.test(text); }
  function joined(parts, sep) { return parts.filter(Boolean).join(sep); }
  function previewNotification() {
    var now = new Date(nowSec() * 1000);
    var vars = { event: '收到新短信', sender: '+8613800138000', message: '这是一条通知样例。实际通知会显示收到的短信原文。',
      timestamp: now.toISOString().slice(0, 19) + 'Z',
      display_time: new Date(now.getTime() + 8 * 3600e3).toISOString().slice(0, 19).replace('T', ' ') + '（北京时间）',
      receiver: '+86 138 0013 8000', receiver_note: '（卡内号码，未验证）', profile: '', sim_type: '实体 SIM', carrier: '中国移动', plmn: '46000',
      iccid_tail: '204417', device: 'SMS FWD', device_id: 'A1B2C3D4E5F6', model: 'ML307R', receive_status: '' };
    vars.sim_info = joined([vars.profile, vars.sim_type], ' · ');
    vars.carrier_info = joined([vars.carrier, vars.plmn && '[' + vars.plmn + ']'], ' ');
    vars.device_info = joined([vars.device, vars.model, vars.device_id], ' · ');
    // Same layout as pushprotocol::notificationDefaultText.
    var builtin = '短信转发 · ' + vars.event + '\n发送者：' + vars.sender + '\n接收号码：' +
      (vars.receiver ? vars.receiver + vars.receiver_note : 'SIM 未提供') + '\n' +
      (vars.sim_info ? '接收卡：' + vars.sim_info + '\n' : '') + (vars.carrier_info ? '运营商：' + vars.carrier_info + '\n' : '') +
      (vars.iccid_tail ? 'ICCID：尾号 ' + vars.iccid_tail + '\n' : '') + (vars.device_info ? '设备：' + vars.device_info + '\n' : '') +
      '时间：' + vars.display_time + '\n\n内容：\n' + vars.message;
    vars.notification = builtin;
    var text = builtin;
    if (notifyTemplate) {
      var lines = [];
      notifyTemplate.split('\n').forEach(function (line) {
        var has = false, val = false;
        var out = line.replace(/\{([a-z_]+)\}/g, function (m, k) {
          if (!Object.prototype.hasOwnProperty.call(vars, k)) return m;
          has = true; if (vars[k]) val = true; return vars[k];
        });
        if (!has || val) lines.push(out);
      });
      var rendered = lines.join('\n');
      if (new TextEncoder().encode(rendered).length <= 4096 && visible(rendered)) text = rendered;
    }
    return { ok: true, sample: true, custom: !!notifyTemplate, template: notifyTemplate,
      title: '短信来自 ' + vars.sender + ' → ' + vars.receiver, text: text, defaultText: builtin,
      maxTemplateBytes: 1024, maxRenderedBytes: 4096, vars: vars };
  }
  function config() {
    var push = [
      channel(true, 2, 'iPhone Bark', 'https://api.day.app/xxxxxxxxxxxx'),
      channel(true, 11, '家庭群通知', 'https://qyapi.weixin.qq.com/cgi-bin/webhook/send?key=xxxx'),
      channel(true, 10, 'Telegram', '', '-1001234567890')
    ];
    while (push.length < 10) push.push(channel(false, 1, '通道' + (push.length + 1)));
    var nets = [{ ssid: 'Home-WiFi', passSet: true }, { ssid: 'Home-WiFi-Backup', passSet: true }];
    while (nets.length < 5) nets.push({ ssid: '', passSet: false });
    var tasks = [
      { type: 1, name: '每日凌晨重启', mode: 1, intervalSeconds: 0, hour: 4, minute: 30, weekday: 1, dayOfMonth: 1, param: '', httpMethod: 0, headers: '', body: '' },
      { type: 3, name: '心跳上报', mode: 0, intervalSeconds: 3600, hour: 1, minute: 30, weekday: 1, dayOfMonth: 1, param: 'https://example.com/ping', httpMethod: 0, headers: '', body: '' }
    ];
    while (tasks.length < 10) tasks.push({ type: 0, name: '任务' + (tasks.length + 1), mode: 0, intervalSeconds: 0, hour: 1, minute: 30, weekday: 1, dayOfMonth: 1, param: '', httpMethod: 0, headers: '', body: '' });
    var w = wifiStatus();
    return {
      ok: true, webUser: 'admin', mustChangePassword: false, adminPhone: '13800138000', manualPhone: '', numberBlackList: '10690000\n95555',
      smtp: { server: 'smtp.qq.com', port: 465, user: 'device@example.com', recipient: 'me@example.com', password: '', passwordSet: true },
      push: push, wifi: { nets: nets, apMode: w.apMode, retry: w.retry },
      brand: { title: 'SMS FWD', sub: '愿你天黑有灯,下雨有伞' }, notifyTemplate: notifyTemplate, tasks: tasks, pollSeconds: 3, apiToken: ''
    };
  }

  var wifiTestStarted = 0;
  var logLines = scenario === 'ap' ? [
    '配置已加载', 'HTTP服务器已启动', '尝试连接WiFi: Home-WiFi', 'WiFi 连接失败: Home-WiFi',
    '尝试连接WiFi: Home-WiFi-Backup', 'WiFi 连接失败: Home-WiFi-Backup',
    '⚠️ 无可用WiFi，已开启配置热点 sms-forwarder，请连接后访问 http://192.168.4.1',
    '已保存的 WiFi 将在后台持续重试，恢复后自动连接并关闭热点，无需重新配网',
    '后台重连未成功，30 秒后再试'
  ] : [
    '配置已加载', 'HTTP服务器已启动', '尝试连接WiFi: Home-WiFi', 'wifi已连接', 'IP地址: 192.168.1.88',
    '信号强度(RSSI): -54 dBm', 'NTP时间同步成功', '模组已就绪 ML307R-DC', 'SIM 卡已识别 · 中国移动',
    '收到短信 来自 10086', '推送成功: iPhone Bark', '推送成功: 家庭群通知'
  ];

  function route(path, method, url, init) {
    var body = init && typeof init.body === 'string' ? new URLSearchParams(init.body) : new URLSearchParams();
    if (path === '/api/brand') return json(200, { ok: true, title: 'SMS FWD', sub: '愿你天黑有灯,下雨有伞' });
    if (path === '/api/login' && method === 'POST') {
      if (!body.get('password')) return json(401, { ok: false, error: 'invalid_credentials' });
      try { store.setItem(AUTH_KEY, '1'); } catch (_) {}
      return json(200, { ok: true, authenticated: true, user: body.get('username') || 'admin', token: 'preview-token' });
    }
    if (path === '/api/logout') { try { store.removeItem(AUTH_KEY); } catch (_) {} return json(200, { ok: true }); }
    if (!authed()) return json(401, { ok: false, error: 'unauthorized' });

    switch (path) {
      case '/api/session': return json(200, { ok: true, authenticated: true, user: 'admin', token: 'preview-token', mustChangePassword: false });
      case '/api/status': return json(200, status());
      case '/api/config':
        if (method === 'POST') {
          if (body.has('notifyTemplate')) {
            var tpl = body.get('notifyTemplate').replace(/\r/g, '');
            if (!visible(tpl)) tpl = '';
            if (new TextEncoder().encode(tpl).length > 1024) return json(400, { ok: false, error: 'template_too_long', message: '通知格式最多 1024 字节（约 340 个汉字）' });
            notifyTemplate = tpl;
          }
          return json(200, { ok: true, message: '预览模式：配置已模拟保存' });
        }
        return json(200, config());
      case '/api/sms':
        return json(200, { ok: true, count: messages.length, unread: messages.filter(function (m) { return !m.read; }).length, capacity: 50, messages: messages });
      case '/api/sms/read':
        messages.forEach(function (m) { if (String(m.id) === body.get('id')) m.read = true; });
        return json(200, { ok: true });
      case '/api/sms/delete':
        messages = messages.filter(function (m) { return String(m.id) !== body.get('id'); });
        return json(200, { ok: true, message: '已删除' });
      case '/api/sms/clear': messages = []; return json(200, { ok: true, message: '已清空' });
      case '/api/sms/send': return json(202, { ok: true, state: 'queued', busy: true, message: '短信已提交，等待模组发送' });
      case '/api/sms/send/status': return json(200, { ok: true, state: 'sent', busy: false, message: '预览模式：短信已模拟发送' });
      case '/api/esim/profiles': return json(200, { ok: true, mode: 'physical', supported: false, iccidTail: '204417', message: '普通 USIM 已识别，短信与运营商选网可正常使用' });
      case '/api/esim/eid': return json(200, { ok: true, eid: '' });
      case '/api/operator':
        return json(200, { ok: true, current: { name: 'CHINA MOBILE', numeric: '46000', act: 7, mode: 0, registered: true },
          networks: [
            { longName: 'CHINA MOBILE', numeric: '46000', act: 7, status: 2 },
            { longName: 'CHN-UNICOM', numeric: '46001', act: 7, status: 1 },
            { longName: 'CHN-CT', numeric: '46011', act: 7, status: 3 }
          ], job: { active: false } });
      case '/api/ota/status':
        return json(200, { ok: true, state: 'up_to_date', currentVersion: 'v2.5.0-preview', latestVersion: 'v2.5.0-preview',
          runningPartition: 'app0', partitionSize: 1966080, progress: 0, supported: true, partitionLayoutCompatible: true, message: '已是最新版本' });
      case '/api/push/preview':
        return json(200, previewNotification());
      case '/api/wifi/scan':
        return json(200, { ok: true, state: 'complete', networks: scenario === 'ap' ? [
          { ssid: 'Neighbor-5F', rssi: -71, channel: 6, secure: true, saved: false, connected: false },
          { ssid: 'ChinaNet-8A2C', rssi: -80, channel: 11, secure: true, saved: false, connected: false }
        ] : [
          { ssid: 'Home-WiFi', rssi: -54, channel: 6, secure: true, saved: true, connected: true },
          { ssid: 'Home-WiFi-Backup', rssi: -63, channel: 1, secure: true, saved: true, connected: false },
          { ssid: 'Neighbor-5F', rssi: -71, channel: 6, secure: true, saved: false, connected: false },
          { ssid: 'CMCC-Guest', rssi: -84, channel: 11, secure: false, saved: false, connected: false }
        ] });
      case '/api/wifi/test':
        if (method === 'POST') { wifiTestStarted = Date.now(); return json(202, { ok: true, state: 'running', active: true, done: false, progress: 10, message: '测试已排队' }); }
        if (Date.now() - wifiTestStarted < 2500) return json(200, { ok: true, state: 'running', active: true, done: false, progress: 55, message: '正在验证 WiFi 名称和密码' });
        return json(200, { ok: true, state: 'complete', active: false, done: true, success: true, restoreOk: true, progress: 100, ip: '192.168.1.88', rssi: -54, message: 'WiFi 连接测试成功，已恢复测试前的网络' });
      case '/api/wifi': return json(200, { ok: true, message: '预览模式：WiFi 已模拟保存（真实设备会重启）' });
      case '/log': return json(200, logLines);
      case '/query': return json(200, { success: true, message: '预览模式：' + (url.searchParams.get('type') || '查询') + ' → OK' });
      case '/api/reboot': return json(200, { ok: true, message: '预览模式：不会真的重启' });
      default:
        if (method === 'POST') return json(200, { ok: true, success: true, message: '预览模式：操作已模拟' });
        return json(404, { ok: false, message: '预览模式未模拟该接口: ' + path });
    }
  }

  window.fetch = function (input, init) {
    var raw = typeof input === 'string' ? input : input.url;
    var url = new URL(raw, 'http://device.local/');
    var method = String((init && init.method) || 'GET').toUpperCase();
    return new Promise(function (resolve) {
      setTimeout(function () { resolve(route(url.pathname, method, url, init)); }, 90 + Math.random() * 160);
    });
  };

  // 预览专用的场景切换条（真实固件里没有）
  document.addEventListener('DOMContentLoaded', function () {
    var bar = document.createElement('div');
    bar.setAttribute('data-preview-bar', '');
    bar.style.cssText = 'position:fixed;right:16px;bottom:' + (innerWidth <= 760 ? 96 : 16) + 'px;z-index:9999;display:flex;align-items:center;gap:4px;padding:4px;border-radius:999px;background:rgba(15,17,22,.9);border:1px solid rgba(255,255,255,.14);backdrop-filter:blur(10px);font:12px/1 system-ui,sans-serif;white-space:nowrap;box-shadow:0 8px 24px rgba(0,0,0,.45)';
    var tag = document.createElement('span');
    tag.textContent = '预览';
    tag.style.cssText = 'padding:0 6px 0 8px;color:#8b93a5';
    bar.appendChild(tag);
    [['normal', '正常联网'], ['ap', '断电后·热点重连中'], ['login', '登录页']].forEach(function (item) {
      var a = document.createElement('a');
      a.textContent = item[1];
      a.href = '?s=' + item[0] + location.hash;
      var on = item[0] === scenario;
      a.style.cssText = 'padding:7px 12px;border-radius:999px;text-decoration:none;color:' + (on ? '#0b0d11' : '#d4d4d8') + ';background:' + (on ? '#e4e4e7' : 'transparent');
      a.addEventListener('click', function () { try { sessionStorage.removeItem('wizSkip'); } catch (_) {} });
      bar.appendChild(a);
    });
    var close = document.createElement('button');
    close.type = 'button';
    close.textContent = '×';
    close.title = '隐藏预览切换条';
    close.style.cssText = 'border:0;background:none;color:#8b93a5;font-size:16px;padding:0 8px;cursor:pointer';
    close.addEventListener('click', function () { bar.remove(); });
    bar.appendChild(close);
    document.body.appendChild(bar);
  });
})();
