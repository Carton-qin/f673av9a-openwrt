'use strict';
'require view';
'require form';

return view.extend({
	render: function() {
		var m, s, o;

		m = new form.Map('pon', 'GPON 注册配置',
			'预存 GPON 认证与 OMCI 身份信息到本机 /etc/config/pon（格式兼容 pbs05/ponwrt）。' +
			'当前阶段四重光发射安全锁强制保持关闭，保存此页面不会启用激光发射。' +
			'待 Stage 3C/3D 完成且 pon0 上线后，请在「网络 → 接口」中新建 PPPoE 接口并绑定 pon0.<宽带VLAN> 进行拨号。');

		/* Section 1: line0 (xpon) */
		s = m.section(form.NamedSection, 'line0', 'xpon', '线路参数（line0）');
		s.addremove = false;

		o = s.option(form.Value, 'device', 'PON 网络设备');
		o.default = 'pon0';
		o.readonly = true;

		o = s.option(form.ListValue, 'mode', 'PON 模式');
		o.value('gpon', 'GPON（F673AV9a 硬件仅支持 GPON）');
		o.default = 'gpon';
		o.readonly = true;

		o = s.option(form.Value, 'serial_number', 'GPON 序列号 (SN)',
			'支持 12 字符格式（如 4 位厂商码 + 8 位十六进制）或 16 位十六进制，仅保存在本机。');
		o.placeholder = '例如 ABCD12345678 或 4142434412345678';
		o.rmempty = true;
		o.validate = function(section_id, value) {
			if (!value)
				return true;
			if (/^[A-Za-z]{4}[0-9A-Fa-f]{8}$/.test(value) || /^[0-9A-Fa-f]{16}$/.test(value))
				return true;
			return '请输入 12 位（4 位字母 + 8 位十六进制）或 16 位十六进制 SN';
		};

		o = s.option(form.Value, 'registration_id', 'Registration ID / PLOAM 密码（可选）',
			'部分运营商 OLT 使用；不超过 36 个字符。');
		o.password = true;
		o.rmempty = true;
		o.validate = function(section_id, value) {
			if (!value || value.length <= 36)
				return true;
			return '长度不能超过 36 个字符';
		};

		o = s.option(form.Value, 'internet_vlan', '宽带业务 VLAN ID（可选备忘）',
			'原厂宽带连接使用的 VLAN（1–4094），供后续 Stage 3D/3E 及 PPPoE 接口 pon0.<VLAN> 对齐使用。');
		o.datatype = 'range(1,4094)';
		o.placeholder = '如 41';
		o.rmempty = true;

		/* Section 2: line0_omci (omci) */
		s = m.section(form.NamedSection, 'line0_omci', 'omci', 'OMCI 与认证身份（line0_omci）');
		s.addremove = false;

		o = s.option(form.Value, 'device', 'OMCI 裸帧接口');
		o.default = 'omci0';
		o.readonly = true;

		o = s.option(form.ListValue, 'omcc_version', 'OMCC 协议版本');
		o.value('0xb0', '0xb0（G.988，推荐）');
		o.value('0x86', '0x86（旧版 G.984.4）');
		o.default = '0xb0';

		o = s.option(form.Flag, 'disable_enhanced_security', '禁用增强安全模式（OMCI MSK）');
		o.default = '0';

		o = s.option(form.Value, 'alloc_id_timeout', 'Alloc-ID 等待超时（秒）',
			'0 表示不超时。');
		o.datatype = 'uinteger';
		o.default = '30';

		o = s.option(form.Value, 'operator_id', '运营商标识 (Operator ID)');
		o.value('CMCC', 'CMCC（中国移动）');
		o.value('CTC', 'CTC（中国电信）');
		o.value('CU', 'CU（中国联通）');
		o.default = 'CMCC';
		o.rmempty = true;

		o = s.option(form.Value, 'loid', 'LOID（宽带识别码，可选）',
			'从原厂光猫页面或本地配置备份中获取，仅保存在本机。');
		o.rmempty = true;

		o = s.option(form.Value, 'loid_password', 'LOID 密码（可选）');
		o.password = true;
		o.rmempty = true;

		o = s.option(form.Value, 'vendor_id', 'Vendor ID（4 字符，可选）');
		o.rmempty = true;
		o.validate = function(section_id, value) {
			if (!value || value.length === 4)
				return true;
			return 'Vendor ID 必须为 4 个字符';
		};

		o = s.option(form.Value, 'equipment_id', 'Equipment ID（可选）');
		o.rmempty = true;

		o = s.option(form.Value, 'hardware_version', '硬件版本（可选）');
		o.rmempty = true;

		o = s.option(form.Value, 'software_version', '软件版本（可选）');
		o.rmempty = true;

		return m.render();
	}
});
