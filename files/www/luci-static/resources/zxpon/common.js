'use strict';
'require baseclass';
'require fs';

var DDM_BASE = '/sys/devices/platform/soc/9a102000.i2c/i2c-0/0-0050';
var GPON_BASE = '/sys/devices/platform/soc/920c0000.gpon-rx';
var PON_NET = '/sys/devices/platform/soc/920c0000.gpon-rx/net/pon0';
var OMCI_NET = '/sys/devices/platform/soc/920c0000.gpon-rx/net/omci0';

function safeRead(path) {
	return fs.read(path).then(function(v) {
		return (v || '').trim();
	}).catch(function() {
		return null;
	});
}

function parseKV(text) {
	var map = {};
	if (!text)
		return map;
	text.split(/\s+/).forEach(function(tok) {
		var i = tok.indexOf('=');
		if (i > 0)
			map[tok.slice(0, i)] = tok.slice(i + 1);
	});
	return map;
}

function ensureCss() {
	if (document.getElementById('zxpon-css'))
		return;
	var link = document.createElement('link');
	link.id = 'zxpon-css';
	link.rel = 'stylesheet';
	link.href = L.resource('zxpon/zxpon.css');
	document.head.appendChild(link);
}

function pill(cls, text) {
	return E('span', { 'class': 'zxpon-pill ' + cls }, text);
}

function rawToDbm(raw100nW) {
	var n = parseInt(raw100nW, 10);
	if (isNaN(n) || n <= 0)
		return null;
	var uW = n * 0.1;
	return { uW: uW, dbm: 10 * Math.log10(uW / 1000.0) };
}

function clampPct(val, min, max) {
	if (val === null || isNaN(val))
		return 0;
	return Math.max(0, Math.min(100, ((val - min) / (max - min)) * 100));
}

function formatTime(d) {
	function pad(n) { return (n < 10 ? '0' : '') + n; }
	return pad(d.getHours()) + ':' + pad(d.getMinutes()) + ':' + pad(d.getSeconds());
}

function evaluateLocks(data) {
	var gpioLine = (data.gpioTxt.split('\n').filter(function(l) {
		return l.indexOf('op-txpower-off') >= 0;
	})[0] || '').trim();
	var gpioLocked = gpioLine.indexOf('out lo') >= 0;
	var statusHex = parseInt(data.ddm.status || '0', 16);
	var softTxDis = !isNaN(statusHex) && !!(statusHex & 0x40);
	var macOptOff = data.sum.opt_pwr_off === '1';
	var macTxClose = data.sum.tx_force_close === '1';
	var labTxOff = data.kill.allow_lab_tx === '0';
	return {
		gpioLine: gpioLine,
		gpioLocked: gpioLocked,
		softTxDis: softTxDis,
		macOptOff: macOptOff,
		macTxClose: macTxClose,
		labTxOff: labTxOff,
		lockedCount: (gpioLocked ? 1 : 0) + (softTxDis ? 1 : 0) + (macOptOff ? 1 : 0) + (macTxClose ? 1 : 0),
		allLocked: gpioLocked && softTxDis && macOptOff && macTxClose && labTxOff
	};
}

function fetchStatus() {
	return Promise.all([
		safeRead(DDM_BASE + '/ddm_summary'),
		safeRead(DDM_BASE + '/cal_loaded'),
		safeRead(GPON_BASE + '/summary'),
		safeRead(GPON_BASE + '/tx_kill'),
		safeRead(GPON_BASE + '/serdes'),
		safeRead(PON_NET + '/ifindex'),
		safeRead(PON_NET + '/carrier'),
		safeRead(OMCI_NET + '/iflink'),
		safeRead(PON_NET + '/xpon/data_path'),
		safeRead(PON_NET + '/xpon/service_ready'),
		safeRead(PON_NET + '/xpon/active_serial_number'),
		safeRead('/sys/kernel/debug/gpio')
	]).then(function(res) {
		return {
			ddm: parseKV(res[0]),
			calLoaded: res[1] === '1',
			sum: parseKV(res[2]),
			kill: parseKV(res[3]),
			sds: parseKV(res[4]),
			ponIdx: res[5] || '-',
			ponCarrier: res[6] || '0',
			omciLink: res[7] || '-',
			dataPath: res[8] || '-',
			svcReady: res[9] === '1',
			activeSn: res[10] || 'none',
			gpioTxt: res[11] || '',
			updatedAt: new Date()
		};
	});
}

function fetchDiagnostics() {
	return Promise.all([
		safeRead(GPON_BASE + '/summary'),
		safeRead(GPON_BASE + '/tx_kill'),
		safeRead(GPON_BASE + '/serdes'),
		safeRead(GPON_BASE + '/stage3c_regs'),
		safeRead(GPON_BASE + '/regs'),
		safeRead(GPON_BASE + '/ploam_log'),
		safeRead(DDM_BASE + '/ddm_summary'),
		safeRead('/sys/kernel/debug/gpio')
	]).then(function(res) {
		return {
			sum: parseKV(res[0]),
			kill: parseKV(res[1]),
			sds: parseKV(res[2]),
			s3c: parseKV(res[3]),
			regsRaw: res[4] || '',
			ploamRaw: res[5] || '',
			ddm: parseKV(res[6]),
			gpioTxt: res[7] || '',
			updatedAt: new Date()
		};
	});
}

function statTile(label, value) {
	return E('div', { 'class': 'zxpon-stat-tile' }, [
		E('div', { 'class': 'zxpon-stat-label' }, label),
		E('div', { 'class': 'zxpon-stat-val' }, value)
	]);
}

function renderHero(data, opts) {
	opts = opts || {};
	var locks = evaluateLocks(data);
	var sds = data.sds || {};
	var sum = data.sum || {};
	var sdsOk = sds.pll_lock === '1' && sds.rx_ready === '1';

	var refreshBtn = E('button', {
		'type': 'button',
		'class': 'zxpon-btn zxpon-btn-primary',
		'click': function(ev) {
			if (!opts.onRefresh)
				return;
			var btn = ev.currentTarget;
			btn.disabled = true;
			btn.textContent = '刷新中...';
			Promise.resolve(opts.onRefresh()).finally(function() {
				btn.disabled = false;
				btn.textContent = '立即刷新';
			});
		}
	}, '立即刷新');

	var nodes = [
		E('div', { 'class': 'zxpon-hero-top' }, [
			E('div', { 'class': 'zxpon-hero-state' }, [
				E('span', { 'class': 'zxpon-beacon ' + (locks.allLocked ? 'is-ok' : 'is-err') }),
				E('div', {}, [
					E('div', { 'class': 'zxpon-hero-headline' },
						locks.allLocked ? '仅接收监测中 · 四重发射锁已激活' : '警告：光发射安全锁存在未确认项'),
					E('div', { 'class': 'zxpon-hero-meta' }, [
						E('span', {}, 'ZX279128S · Semtech GN25L95 · GPON'),
						pill(locks.allLocked ? 'is-ok' : 'is-err', locks.allLocked ? 'TX 锁定关闭' : '检查安全锁'),
						E('span', {}, '更新于 ' + formatTime(data.updatedAt))
					])
				])
			]),
			E('div', { 'class': 'zxpon-actions' }, [
				refreshBtn,
				opts.showQuickNav ? E('a', { 'class': 'zxpon-btn', 'href': L.url('admin/network/zxpon/config') }, '自定义参数') : '',
				opts.showQuickNav ? E('a', { 'class': 'zxpon-btn', 'href': L.url('admin/network/zxpon/diagnostics') }, '诊断与备份') : ''
			])
		]),
		E('div', { 'class': 'zxpon-hero-stats' }, [
			statTile('ONU 状态', sum.onu_state || '-'),
			statTile('ONU-ID', sum.onu_id || '-'),
			statTile('SerDes 锁相', sdsOk ? 'PLL+RX 就绪' : '未同步'),
			statTile('发射安全锁', locks.allLocked ? (locks.lockedCount + '/4 + lab=0') : (locks.lockedCount + '/4 异常'))
		]),
		E('div', { 'class': 'zxpon-lock-strip' }, [
			E('span', { 'class': 'zxpon-lock-label' }, '四重锁详情'),
			pill(locks.gpioLocked ? 'is-ok' : 'is-err', locks.gpioLocked ? 'gpio3.2 LOW' : (locks.gpioLine || 'gpio3.2 未知')),
			pill(locks.softTxDis ? 'is-ok' : 'is-err', locks.softTxDis ? 'TX_DISABLE=1' : 'TX_DISABLE 未置位'),
			pill(locks.macOptOff ? 'is-ok' : 'is-err', locks.macOptOff ? 'OPT_PWR_OFF=1' : 'OPT_PWR_OFF 未置位'),
			pill(locks.macTxClose ? 'is-ok' : 'is-err', locks.macTxClose ? 'LASER_CLOSE=1' : 'LASER_CLOSE 未置位'),
			pill(locks.labTxOff ? 'is-ok' : 'is-err', locks.labTxOff ? 'allow_lab_tx=0' : 'allow_lab_tx 开启')
		])
	];

	return E('div', { 'class': 'zxpon-hero ' + (locks.allLocked ? 'is-ok' : 'is-err') }, nodes);
}

function kvRow(k, v, mono) {
	return E('div', { 'class': 'zxpon-kv-row' }, [
		E('span', { 'class': 'zxpon-kv-k' }, k),
		E('span', { 'class': 'zxpon-kv-v' + (mono ? ' zxpon-mono' : '') }, v)
	]);
}

function counterTile(k, v) {
	return E('div', { 'class': 'zxpon-counter' }, [
		E('div', { 'class': 'zxpon-counter-k' }, k),
		E('div', { 'class': 'zxpon-counter-v' }, (v !== undefined && v !== null && v !== '') ? String(v) : '-')
	]);
}

return baseclass.extend({
	ensureCss: ensureCss,
	pill: pill,
	rawToDbm: rawToDbm,
	clampPct: clampPct,
	formatTime: formatTime,
	evaluateLocks: evaluateLocks,
	fetchStatus: fetchStatus,
	fetchDiagnostics: fetchDiagnostics,
	renderHero: renderHero,
	kvRow: kvRow,
	counterTile: counterTile
});
