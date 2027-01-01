'use strict';
'require view';
'require poll';
'require zxpon.common as xp';

function ddmItem(opts) {
	return E('div', { 'class': 'zxpon-ddm-item' }, [
		E('div', { 'class': 'zxpon-ddm-head' }, [
			E('span', { 'class': 'zxpon-ddm-label' }, opts.label),
			xp.pill(opts.cls, opts.badge)
		]),
		E('div', { 'class': 'zxpon-ddm-val' }, [
			opts.val,
			opts.unit ? E('span', { 'class': 'zxpon-ddm-unit' }, opts.unit) : ''
		]),
		E('div', { 'class': 'zxpon-meter ' + opts.cls }, [
			E('span', { 'style': 'width:' + opts.pct.toFixed(1) + '%;' })
		]),
		E('div', { 'class': 'zxpon-ddm-foot' }, opts.foot)
	]);
}

function renderStatus(container, data, onRefresh) {
	var ddm = data.ddm;
	var sum = data.sum;
	var sds = data.sds;

	var rx = xp.rawToDbm(ddm.rx_100nW);
	var rxM = { cls: 'is-muted', badge: '无光信号', val: '无信号', unit: '', pct: 0, foot: '0.0 µW · 安全区间 -27..-8 dBm' };
	if (rx) {
		var rc = 'is-ok', rb = '正常';
		if (rx.dbm > -8) { rc = 'is-err'; rb = '告警'; }
		else if (rx.dbm < -27) { rc = 'is-warn'; rb = '偏弱'; }
		else if (rx.dbm < -24) { rc = 'is-info'; rb = '边缘'; }
		rxM = {
			cls: rc, badge: rb, val: rx.dbm.toFixed(2), unit: 'dBm',
			pct: xp.clampPct(rx.dbm, -32, -5),
			foot: rx.uW.toFixed(1) + ' µW · 安全区间 -27..-8 dBm'
		};
	}

	var tx = xp.rawToDbm(ddm.tx_100nW);
	var txM = { cls: 'is-ok', badge: '已锁关', val: '已关闭', unit: '', pct: 0, foot: '0.0 µW · 发射安全锁保护中' };
	if (tx) {
		txM = {
			cls: 'is-warn', badge: '检测到发射', val: tx.dbm.toFixed(2), unit: 'dBm',
			pct: xp.clampPct(tx.dbm, -10, 8),
			foot: tx.uW.toFixed(1) + ' µW · 范围 +0.5..+5 dBm'
		};
	}

	var biasMa = ddm.bias_uA !== undefined ? (parseInt(ddm.bias_uA, 10) / 1000) : NaN;
	var biasM = isNaN(biasMa)
		? { cls: 'is-muted', badge: '无数据', val: '-', unit: '', pct: 0, foot: '偏置电流' }
		: {
			cls: biasMa <= 1 ? 'is-ok' : 'is-info',
			badge: biasMa <= 1 ? '零偏置' : '工作中',
			val: biasMa.toFixed(3), unit: 'mA',
			pct: xp.clampPct(biasMa, 0, 50),
			foot: biasMa <= 1 ? '激光器未加偏置' : '安全区间 5..40 mA'
		};

	var tempC = ddm.temp_mC !== undefined ? (parseInt(ddm.temp_mC, 10) / 1000) : NaN;
	var tCls = 'is-muted', tBadge = '无数据';
	if (!isNaN(tempC)) {
		if (tempC >= 70) { tCls = 'is-err'; tBadge = '告警'; }
		else if (tempC >= 58) { tCls = 'is-warn'; tBadge = '边缘'; }
		else { tCls = 'is-ok'; tBadge = '正常'; }
	}

	var vccV = ddm.vcc_mV !== undefined ? (parseInt(ddm.vcc_mV, 10) / 1000) : NaN;
	var vCls = 'is-muted', vBadge = '无数据';
	if (!isNaN(vccV)) {
		if (vccV >= 3.13 && vccV <= 3.47) { vCls = 'is-ok'; vBadge = '正常'; }
		else { vCls = 'is-warn'; vBadge = '异常'; }
	}

	while (container.firstChild)
		container.removeChild(container.firstChild);

	/* 1. ZWRT Hero card with 4 stat tiles + actions */
	container.appendChild(xp.renderHero(data, { showQuickNav: true, onRefresh: onRefresh }));

	/* 2. Unified Optical Transceiver Telemetry (SFF-8472 DDM) card */
	container.appendChild(E('div', { 'class': 'zxpon-card' }, [
		E('div', { 'class': 'zxpon-card-header' }, [
			E('div', {}, [
				E('h3', { 'class': 'zxpon-card-title' }, '光模块遥测（SFF-8472 DDM）'),
				E('div', { 'class': 'zxpon-card-sub' }, 'Semtech GN25L95 · 经由原生 i2c-zx279128s 只读采集（每 3 秒刷新）')
			]),
			xp.pill(data.calLoaded ? 'is-ok' : 'is-err', data.calLoaded ? '已加载出厂校准' : '校准未加载')
		]),
		E('div', { 'class': 'zxpon-ddm-grid' }, [
			ddmItem({ label: '接收光功率 (RX)', cls: rxM.cls, badge: rxM.badge, val: rxM.val, unit: rxM.unit, pct: rxM.pct, foot: rxM.foot }),
			ddmItem({ label: '发送光功率 (TX)', cls: txM.cls, badge: txM.badge, val: txM.val, unit: txM.unit, pct: txM.pct, foot: txM.foot }),
			ddmItem({ label: '激光器偏置电流', cls: biasM.cls, badge: biasM.badge, val: biasM.val, unit: biasM.unit, pct: biasM.pct, foot: biasM.foot }),
			ddmItem({ label: '光模块温度', cls: tCls, badge: tBadge, val: isNaN(tempC) ? '-' : tempC.toFixed(2), unit: isNaN(tempC) ? '' : '°C', pct: xp.clampPct(tempC, 0, 85), foot: '安全区间 0..70 °C' }),
			ddmItem({ label: '供电电压', cls: vCls, badge: vBadge, val: isNaN(vccV) ? '-' : vccV.toFixed(3), unit: isNaN(vccV) ? '' : 'V', pct: xp.clampPct(vccV, 2.9, 3.6), foot: '安全区间 3.13..3.47 V' })
		])
	]));

	/* 3. Two-column: Physical Layer & Security + Protocol & Reliability Counters */
	container.appendChild(E('div', { 'class': 'zxpon-grid-2' }, [
		E('div', { 'class': 'zxpon-card' }, [
			E('div', { 'class': 'zxpon-card-header' }, [
				E('div', {}, [
					E('h3', { 'class': 'zxpon-card-title' }, '物理层与安全'),
					E('div', { 'class': 'zxpon-card-sub' }, 'SerDes 锁相、LOS 信号、芯片标识与中断状态')
				]),
				xp.pill(sds.pll_lock === '1' && sds.rx_ready === '1' ? 'is-ok' : 'is-muted',
					sds.pll_lock === '1' && sds.rx_ready === '1' ? 'SerDes 就绪' : '未同步')
			]),
			E('div', { 'class': 'zxpon-kv-list' }, [
				xp.kvRow('光模块芯片 / Ready', 'chip_id=' + (ddm.chip_id || '-') + ' · ready=' + (ddm.ready || '-'), true),
				xp.kvRow('A2h[0x6e] / LOS', [
					E('span', { 'class': 'zxpon-mono' }, ddm.status || '-'),
					xp.pill(ddm.los === '0' ? 'is-ok' : 'is-muted', ddm.los === '0' ? '有光输入' : (ddm.los === '1' ? 'LOS 无光' : '未知'))
				]),
				xp.kvRow('SerDes 锁相', [
					xp.pill(sds.pll_lock === '1' ? 'is-ok' : 'is-muted', sds.pll_lock === '1' ? 'PLL 锁定' : 'PLL 未锁'),
					xp.pill(sds.rx_ready === '1' ? 'is-ok' : 'is-muted', sds.rx_ready === '1' ? 'RX 就绪' : 'RX 未就绪'),
					E('span', { 'class': 'zxpon-mono' }, 'err=' + (sds.err_cnt || '0'))
				]),
				xp.kvRow('RX 告警 / 中断', 'alarm=' + (sum.alarm || '-') + ' · irq=' + (sum.irq || '-') + ' · cnt=' + (sum.irq_cnt || '0'), true),
				xp.kvRow('中断细分计数', 'a0=' + (sum.a0 || '0') + ' · a1=' + (sum.a1 || '0') + ' · e8=' + (sum.e8 || '0'), true)
			])
		]),

		E('div', { 'class': 'zxpon-card' }, [
			E('div', { 'class': 'zxpon-card-header' }, [
				E('div', {}, [
					E('h3', { 'class': 'zxpon-card-title' }, '协议与可靠性计数'),
					E('div', { 'class': 'zxpon-card-sub' }, '下行 GTC / FEC / GEM / PLOAM 硬件统计')
				])
			]),
			E('div', { 'class': 'zxpon-counters' }, [
				xp.counterTile('GTC 帧', sum.gtc || '0'),
				xp.counterTile('PSYN', sum.psyn || '0'),
				xp.counterTile('FP8K', sum.fp8k || '0'),
				xp.counterTile('DSYN', sum.dsyn || '0'),
				xp.counterTile('SF', sum.sf || '0'),
				xp.counterTile('BIP 误码', sum.bip_err || '0'),
				xp.counterTile('FEC 码字', sum.fec_cw || '0'),
				xp.counterTile('FEC 不可纠', sum.fec_ucw || '0'),
				xp.counterTile('GEM 有效', sum.gem_valid || '0'),
				xp.counterTile('GEM 空闲', sum.gem_idle || '0'),
				xp.counterTile('PLOAM 下行', sum.ploam_dn || '0'),
				xp.counterTile('PLOAM 广播', sum.ploam_bcast || '0'),
				xp.counterTile('PLOAM 本机', sum.ploam_onuid || '0'),
				xp.counterTile('PLOAM 空闲', sum.ploam_idle || '0'),
				xp.counterTile('PLOAM 溢出', sum.ploam_full || '0'),
				xp.counterTile('PLOAM CRC', sum.ploam_crc || '0')
			])
		])
	]));

	/* 4. PON Network Interfaces & Skeleton table (ZWRT style) */
	container.appendChild(E('div', { 'class': 'zxpon-card' }, [
		E('div', { 'class': 'zxpon-card-header' }, [
			E('div', {}, [
				E('h3', { 'class': 'zxpon-card-title' }, 'PON 网络接口与协议栈骨架'),
				E('div', { 'class': 'zxpon-card-sub' }, '对齐 pbs05/ponwrt 的 Generic Netlink v1 接口绑定（当前为只读骨架）')
			]),
			xp.pill(data.svcReady ? 'is-ok' : 'is-info', data.svcReady ? '业务就绪' : '待连接实验 OLT')
		]),
		E('div', { 'class': 'zxpon-table-wrap' }, [
			E('table', { 'class': 'zxpon-table' }, [
				E('thead', {}, E('tr', {}, [
					E('th', {}, '接口'),
					E('th', {}, '用途'),
					E('th', {}, 'ifindex / iflink'),
					E('th', {}, 'Carrier'),
					E('th', {}, '数据通路'),
					E('th', {}, '当前激活 SN')
				])),
				E('tbody', {}, [
					E('tr', {}, [
						E('td', { 'class': 'zxpon-mono' }, 'pon0'),
						E('td', {}, 'GPON 数据面骨架'),
						E('td', { 'class': 'zxpon-mono' }, 'ifindex=' + data.ponIdx),
						E('td', {}, xp.pill(data.ponCarrier === '1' ? 'is-ok' : 'is-muted', data.ponCarrier === '1' ? 'UP' : 'DOWN (锁定)')),
						E('td', { 'class': 'zxpon-mono' }, data.dataPath),
						E('td', { 'class': 'zxpon-mono' }, data.activeSn)
					]),
					E('tr', {}, [
						E('td', { 'class': 'zxpon-mono' }, 'omci0@pon0'),
						E('td', {}, 'OMCI 裸帧控制通道'),
						E('td', { 'class': 'zxpon-mono' }, 'iflink=' + data.omciLink),
						E('td', {}, xp.pill(data.svcReady ? 'is-ok' : 'is-muted', data.svcReady ? 'READY' : 'IDLE')),
						E('td', { 'class': 'zxpon-mono' }, 'raw-omci'),
						E('td', { 'class': 'zxpon-mono' }, '-')
					])
				])
			])
		])
	]));
}

return view.extend({
	load: function() {
		xp.ensureCss();
		return xp.fetchStatus();
	},

	render: function(initial) {
		var container = E('div', { 'class': 'zxpon-root', 'id': 'zxpon-status-root' });
		var refresh = function() {
			return xp.fetchStatus().then(function(res) {
				renderStatus(container, res, refresh);
			});
		};

		renderStatus(container, initial, refresh);
		poll.add(refresh, 3);
		return container;
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
