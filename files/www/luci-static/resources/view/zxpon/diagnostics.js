'use strict';
'require view';
'require poll';
'require zxpon.common as xp';

function copyText(text, hintNode) {
	var done = function() {
		hintNode.textContent = '已复制';
		window.setTimeout(function() { hintNode.textContent = ''; }, 1800);
	};
	if (navigator.clipboard && navigator.clipboard.writeText) {
		navigator.clipboard.writeText(text).then(done).catch(function() {
			hintNode.textContent = '复制失败';
		});
		return;
	}
	var ta = document.createElement('textarea');
	ta.value = text;
	ta.style.position = 'fixed';
	ta.style.opacity = '0';
	document.body.appendChild(ta);
	ta.select();
	try {
		document.execCommand('copy');
		done();
	} catch (e) {
		hintNode.textContent = '复制失败';
	}
	document.body.removeChild(ta);
}

return view.extend({
	filterText: '',

	load: function() {
		xp.ensureCss();
		return xp.fetchDiagnostics();
	},

	renderDiag: function(container, data, onRefresh) {
		var self = this;
		var s3c = data.s3c;
		var ploamLines = (data.ploamRaw || '').split('\n').filter(Boolean);
		var ploamHdr = ploamLines[0] || 'captured=0 buffered=0 dropped=0';
		var bodyLines = ploamLines.slice(1);
		var q = (self.filterText || '').trim().toLowerCase();
		var filtered = q
			? bodyLines.filter(function(l) { return l.toLowerCase().indexOf(q) >= 0; })
			: bodyLines;
		var ploamBody = filtered.length
			? filtered.join('\n')
			: (q ? '当前筛选条件未匹配到下行 PLOAM 消息。' : '当前未接入下行光纤，暂无捕获到的下行 PLOAM 消息。');
		var regsBody = data.regsRaw || '暂无寄存器快照数据。';

		var ploamHint = E('span', { 'class': 'zxpon-copy-hint' });
		var regsHint = E('span', { 'class': 'zxpon-copy-hint' });
		var logPre = E('pre', { 'class': 'zxpon-term' }, ploamBody);

		var filterInput = E('input', {
			'type': 'text',
			'class': 'zxpon-input',
			'value': self.filterText,
			'placeholder': '按 msg_id / onu_id / 十六进制关键字筛选...',
			'input': function(ev) {
				self.filterText = ev.target.value;
				var nq = self.filterText.trim().toLowerCase();
				var next = nq
					? bodyLines.filter(function(l) { return l.toLowerCase().indexOf(nq) >= 0; })
					: bodyLines;
				logPre.textContent = next.length
					? next.join('\n')
					: (nq ? '当前筛选条件未匹配到下行 PLOAM 消息。' : '当前未接入下行光纤，暂无捕获到的下行 PLOAM 消息。');
			}
		});

		while (container.firstChild)
			container.removeChild(container.firstChild);

		/* 1. Hero bar */
		container.appendChild(xp.renderHero(data, { showQuickNav: false, onRefresh: onRefresh }));

		/* 2. Live Downlink PLOAM Capture Ring (ZWRT Diagnostics order) */
		container.appendChild(E('div', { 'class': 'zxpon-card' }, [
			E('div', { 'class': 'zxpon-card-header' }, [
				E('div', {}, [
					E('h3', { 'class': 'zxpon-card-title' }, '下行 PLOAM 抓包环形缓冲区'),
					E('div', { 'class': 'zxpon-card-sub' }, '来自只读内核环形缓冲（每 3 秒自动更新，不涉及任何上行发射）')
				]),
				xp.pill('is-info', ploamHdr)
			]),
			E('div', { 'class': 'zxpon-toolbar' }, [
				filterInput,
				ploamHint,
				E('button', {
					'type': 'button',
					'class': 'zxpon-btn',
					'click': function() { copyText(ploamHdr + '\n' + logPre.textContent, ploamHint); }
				}, '复制日志')
			]),
			logPre
		]));

		/* 3. Stage 3C Register Inspector */
		container.appendChild(E('div', { 'class': 'zxpon-card' }, [
			E('div', { 'class': 'zxpon-card-header' }, [
				E('div', {}, [
					E('h3', { 'class': 'zxpon-card-title' }, 'Stage 3C 硬件寄存器检查器（只读）'),
					E('div', { 'class': 'zxpon-card-sub' }, '测距、前导码/定界符、OMCC 与 BWmap 突发计数（stage3c_regs）')
				]),
				xp.pill('is-muted', 'RO Snapshot')
			]),
			E('div', { 'class': 'zxpon-counters' }, [
				xp.counterTile('rsp_time', s3c.rsp_time),
				xp.counterTile('eqd', s3c.eqd),
				xp.counterTile('pre_eqd', s3c.pre_eqd),
				xp.counterTile('tx_preamble', s3c.tx_preamble),
				xp.counterTile('tx_delim', s3c.tx_delim),
				xp.counterTile('omci_port_id', s3c.omci_port_id),
				xp.counterTile('gem_eth_len', s3c.gem_eth_len),
				xp.counterTile('gem_omci_len', s3c.gem_omci_len),
				xp.counterTile('static_tcont', s3c.static_tcont),
				xp.counterTile('alloc_rcv', s3c.alloc_rcv || '0'),
				xp.counterTile('alloc_crc_err', s3c.alloc_crc_err || '0'),
				xp.counterTile('tx_burst', s3c.tx_burst || '0'),
				xp.counterTile('tx_gem', s3c.tx_gem || '0')
			])
		]));

		/* 4. Raw Register Snapshot */
		container.appendChild(E('div', { 'class': 'zxpon-card' }, [
			E('div', { 'class': 'zxpon-card-header' }, [
				E('div', {}, [
					E('h3', { 'class': 'zxpon-card-title' }, '底层寄存器原始快照 (regs)'),
					E('div', { 'class': 'zxpon-card-sub' }, '仅用于硬件调试比对，不含任何 SN / LOID / MAC 等隐私信息')
				]),
				E('div', { 'class': 'zxpon-actions' }, [
					regsHint,
					E('button', {
						'type': 'button',
						'class': 'zxpon-btn',
						'click': function() { copyText(regsBody, regsHint); }
					}, '复制快照')
				])
			]),
			E('pre', { 'class': 'zxpon-term' }, regsBody)
		]));
	},

	render: function(initial) {
		var self = this;
		var container = E('div', { 'class': 'zxpon-root', 'id': 'zxpon-diag-root' });
		var refresh = function() {
			return xp.fetchDiagnostics().then(function(res) {
				self.renderDiag(container, res, refresh);
			});
		};

		self.renderDiag(container, initial, refresh);
		poll.add(refresh, 3);
		return container;
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
