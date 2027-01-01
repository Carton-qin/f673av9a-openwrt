'use strict';
'require view';
'require form';
'require uci';
'require zxpon.common as xp';

/* Helper to edit /etc/config/pon omci 'line0_omci' fields inside the single 4-tab section */
function omciOption(section, tab, OptionType, key, title, desc) {
	var o = section.taboption(tab, OptionType, 'omci_' + key, title, desc);
	o.cfgvalue = function() {
		return uci.get('pon', 'line0_omci', key);
	};
	o.write = function(section_id, value) {
		uci.set('pon', 'line0_omci', key, value);
	};
	o.remove = function() {
		uci.unset('pon', 'line0_omci', key);
	};
	return o;
}

return view.extend({
	load: function() {
		xp.ensureCss();
		return Promise.all([
			uci.load('pon'),
			xp.fetchStatus()
		]);
	},

	render: function(loaded) {
		var status = loaded[1];
		var locks = xp.evaluateLocks(status);
		var m, s, o;

		var summaryCard = E('div', { 'class': 'zxpon-card' }, [
			E('div', { 'class': 'zxpon-card-header' }, [
				E('div', {}, [
					E('h3', { 'class': 'zxpon-card-title' }, '硬件标识与状态速览'),
					E('div', { 'class': 'zxpon-card-sub' }, '参数写入本机 /etc/config/pon（兼容 pbs05/ponwrt），保存不会解锁光发射')
				]),
				xp.pill(locks.allLocked ? 'is-ok' : 'is-err', locks.allLocked ? '四重 TX 锁已激活' : '安全锁异常')
			]),
			E('div', { 'class': 'zxpon-hero-stats', 'style': 'padding-top:0;border-top:none;' }, [
				E('div', { 'class': 'zxpon-stat-tile' }, [
					E('div', { 'class': 'zxpon-stat-label' }, 'SoC / 光模块'),
					E('div', { 'class': 'zxpon-stat-val' }, 'ZX279128S / GN25L95')
				]),
				E('div', { 'class': 'zxpon-stat-tile' }, [
					E('div', { 'class': 'zxpon-stat-label' }, '工作模式'),
					E('div', { 'class': 'zxpon-stat-val' }, 'GPON (只收)')
				]),
				E('div', { 'class': 'zxpon-stat-tile' }, [
					E('div', { 'class': 'zxpon-stat-label' }, '协议接口'),
					E('div', { 'class': 'zxpon-stat-val' }, 'pon0 / omci0')
				]),
				E('div', { 'class': 'zxpon-stat-tile' }, [
					E('div', { 'class': 'zxpon-stat-label' }, '校准状态'),
					E('div', { 'class': 'zxpon-stat-val' }, status.calLoaded ? '已加载' : '未加载')
				])
			])
		]);

		m = new form.Map('pon', 'PON 自定义参数',
			'按 ZWRT 四标签结构组织：日常只需填写「链路与硬件」中的 VLAN 和「OLT 认证」中的 SN / LOID。');

		/* Single 4-tab NamedSection mirroring ZWRT layout */
		s = m.section(form.NamedSection, 'line0', 'xpon');
		s.addremove = false;
		s.tab('general', '链路与硬件');
		s.tab('auth', 'OLT 认证');
		s.tab('identity', 'ONU 标识');
		s.tab('advanced', '安全与通道');

		/* Tab 1: Link & Hardware */
		o = s.taboption('general', form.ListValue, 'mode', 'PON 工作模式');
		o.value('gpon', 'GPON（F673AV9a 硬件仅支持 GPON）');
		o.default = 'gpon';
		o.readonly = true;

		o = s.taboption('general', form.Value, 'device', 'PON 网络接口');
		o.default = 'pon0';
		o.readonly = true;

		o = s.taboption('general', form.Value, 'internet_vlan', '宽带业务 VLAN ID',
			'后续 Stage 3D/3E 宽带 PPPoE 接口 pon0.<VLAN> 使用（1–4094）。');
		o.datatype = 'range(1,4094)';
		o.placeholder = '如 41';
		o.rmempty = true;

		o = s.taboption('general', form.Value, 'iptv_vlan', 'IPTV VLAN ID（可选）',
			'仅作备忘，后续在「网络 → 接口」为 pon0.<IPTV_VLAN> 建桥接或 IPoE/PPPoE 接口使用。');
		o.datatype = 'range(1,4094)';
		o.placeholder = '不用 IPTV 可留空';
		o.rmempty = true;

		/* Tab 2: OLT Authentication */
		o = s.taboption('auth', form.Value, 'serial_number', 'GPON 序列号 (SN)',
			'光猫背面标签或原厂配置中的 12 位（4 位字母 + 8 位十六进制）或 16 位十六进制 SN。');
		o.placeholder = '例如 ABCD12345678';
		o.rmempty = true;
		o.validate = function(section_id, value) {
			if (!value)
				return true;
			if (/^[A-Za-z]{4}[0-9A-Fa-f]{8}$/.test(value) || /^[0-9A-Fa-f]{16}$/.test(value))
				return true;
			return '请输入 12 位（4 位字母 + 8 位十六进制）或 16 位十六进制 SN';
		};

		o = omciOption(s, 'auth', form.Value, 'loid', 'LOID（宽带识别码）',
			'国内三大运营商常见注册码；从原厂光猫页面或本地配置获取，仅存本机。');
		o.rmempty = true;

		o = omciOption(s, 'auth', form.Value, 'loid_password', 'LOID 密码（可选）');
		o.password = true;
		o.rmempty = true;

		o = s.taboption('auth', form.Value, 'registration_id', 'Registration ID / PLOAM 密码',
			'仅少数地区 OLT 使用，通常留空；不超过 36 个字符。');
		o.password = true;
		o.rmempty = true;
		o.validate = function(section_id, value) {
			if (!value || value.length <= 36)
				return true;
			return '长度不能超过 36 个字符';
		};

		o = omciOption(s, 'auth', form.Value, 'operator_id', '运营商标识 (Operator ID)');
		o.value('CMCC', 'CMCC（中国移动）');
		o.value('CTC', 'CTC（中国电信）');
		o.value('CU', 'CU（中国联通）');
		o.default = 'CMCC';
		o.rmempty = true;

		/* Tab 3: ONU Identity */
		o = omciOption(s, 'identity', form.Value, 'vendor_id', 'Vendor ID（4 字符）');
		o.rmempty = true;
		o.validate = function(section_id, value) {
			if (!value || value.length === 4)
				return true;
			return 'Vendor ID 必须为 4 个字符';
		};

		o = omciOption(s, 'identity', form.Value, 'equipment_id', 'Equipment ID / 型号');
		o.rmempty = true;

		o = omciOption(s, 'identity', form.Value, 'hardware_version', '硬件版本');
		o.rmempty = true;

		o = omciOption(s, 'identity', form.Value, 'software_version', '软件版本');
		o.rmempty = true;

		o = omciOption(s, 'identity', form.ListValue, 'omcc_version', 'OMCC 协议版本');
		o.value('0xb0', '0xb0（G.988，推荐）');
		o.value('0x86', '0x86（旧版 G.984.4）');
		o.default = '0xb0';

		/* Tab 4: Security & Channel */
		o = omciOption(s, 'advanced', form.Value, 'device', 'OMCI 裸帧接口');
		o.default = 'omci0';
		o.readonly = true;

		o = omciOption(s, 'advanced', form.Flag, 'disable_enhanced_security', '禁用增强安全模式（OMCI MSK / ME 332）');
		o.default = '0';

		o = omciOption(s, 'advanced', form.Value, 'alloc_id_timeout', 'Alloc-ID 等待超时（秒）',
			'0 表示不超时。');
		o.datatype = 'uinteger';
		o.default = '30';

		o = s.taboption('advanced', form.DummyValue, '_tx_safety', '四重光发射安全锁');
		o.cfgvalue = function() {
			return locks.allLocked
				? '已锁定（gpio3.2 LOW / TX_DISABLE=1 / OPT_PWR_OFF=1 / LASER_CLOSE=1 / allow_lab_tx=0）'
				: '存在未确认锁项，请在「链路与光功率」查看详情';
		};

		return m.render().then(function(node) {
			return E('div', { 'class': 'zxpon-root' }, [ summaryCard, node ]);
		});
	}
});
