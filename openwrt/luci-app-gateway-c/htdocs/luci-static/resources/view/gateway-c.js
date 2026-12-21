'use strict';
'require view';
'require form';
'require poll';
'require rpc';
'require ui';

var callServiceList = rpc.declare({
	object: 'service',
	method: 'list',
	params: [ 'name' ],
	expect: { '': {} }
});

var callStatus = rpc.declare({
	object: 'luci.gateway-c',
	method: 'status',
	expect: { '': {} }
});

var callAccessLog = rpc.declare({
	object: 'luci.gateway-c',
	method: 'access_log',
	expect: { '': {} }
});

var callReset = rpc.declare({
	object: 'luci.gateway-c',
	method: 'reset',
	expect: { '': {} }
});

/* Capability ids the gateway understands in its "disabled" list. */
var capabilities = [
	[ 'ssh', _('SSH terminal') ],
	[ 'serial', _('Serial ports') ],
	[ 'udp', _('UDP forwarding') ],
	[ 'stcp', _('TLS forwarding') ],
	[ 'ws', _('WebSocket forwarding') ],
	[ 'mdns', _('mDNS device discovery') ],
	[ 'portscan', _('Port scan') ],
	[ 'sysstatus', _('System status') ],
	[ 'multicast', _('Multicast UDP') ],
	[ 'p2p', _('Peer-to-peer connections') ],
	[ 'ipv6', _('IPv6 address report') ],
	[ 'tap', _('Virtual network (tap)') ],
	[ 'tun', _('Virtual network (tun)') ],
	[ 'desktop', _('Remote desktop detection') ]
];

function isRunning(services) {
	try {
		var instances = services['gateway-c'].instances;
		for (var name in instances)
			if (instances[name].running)
				return true;
	}
	catch (e) {}
	return false;
}

function formatUptime(seconds) {
	var d = Math.floor(seconds / 86400),
	    h = Math.floor(seconds % 86400 / 3600),
	    m = Math.floor(seconds % 3600 / 60),
	    s = Math.floor(seconds % 60);

	if (d > 0)
		return '%dd %dh %dm'.format(d, h, m);
	if (h > 0)
		return '%dh %dm %ds'.format(h, m, s);
	return '%dm %ds'.format(m, s);
}

function badge(text, color) {
	return E('strong', { 'style': 'color:' + color }, [ text ]);
}

function maskId(id) {
	var s = id == null ? '' : String(id).trim();
	if (s.length <= 14)
		return s;
	return s.slice(0, 8) + '…' + s.slice(-4);
}

function copyText(text, btn) {
	var s = text == null ? '' : String(text);
	if (!s)
		return;

	function done(ok) {
		if (!btn)
			return;
		btn.textContent = ok ? _('Copied') : _('Copy');
		window.setTimeout(function() {
			if (btn)
				btn.textContent = _('Copy');
		}, 1500);
	}

	function fallback() {
		try {
			var ta = document.createElement('textarea');
			ta.value = s;
			ta.setAttribute('readonly', '');
			ta.style.position = 'fixed';
			ta.style.top = '-9999px';
			ta.style.opacity = '0';
			document.body.appendChild(ta);
			ta.select();
			if (ta.setSelectionRange)
				ta.setSelectionRange(0, s.length);
			var ok = document.execCommand && document.execCommand('copy');
			document.body.removeChild(ta);
			done(!!ok);
		}
		catch (e) {
			done(false);
		}
	}

	if (navigator.clipboard && navigator.clipboard.writeText) {
		navigator.clipboard.writeText(s).then(function() { done(true); }, fallback);
	}
	else {
		fallback();
	}
}

function setContent(node, children) {
	while (node.firstChild)
		node.removeChild(node.firstChild);
	(Array.isArray(children) ? children : [ children ]).forEach(function(c) {
		node.appendChild(typeof(c) == 'string' ? document.createTextNode(c) : c);
	});
}

return view.extend({
	/* The QR code only changes when the gateway gets a new identity. */
	qrSvg: null,

	/* Keep QR hidden until the user explicitly opens it. */
	qrVisible: false,

	/* Rendered runId; avoid resetting the Copy button on every poll tick. */
	renderedRunId: null,

	/* The rendered page; the status and log nodes are looked up in it. */
	root: null,

	node: function(id) {
		return this.root ? this.root.querySelector('#' + id) : null;
	},

	load: function() {
		return this.fetchState();
	},

	fetchState: function() {
		return Promise.all([
			L.resolveDefault(callServiceList('gateway-c'), {}),
			L.resolveDefault(callStatus(), {}),
			L.resolveDefault(callAccessLog(), {})
		]);
	},

	syncQrView: function() {
		var img = this.node('gwc-qr'),
		    warn = this.node('gwc-qr-warn'),
		    btn = this.node('gwc-qr-toggle');

		if (!img || !warn || !btn)
			return;

		if (this.qrSvg) {
			warn.style.display = '';
			btn.style.display = '';
			btn.textContent = this.qrVisible ? _('Hide QR code') : _('Show QR code');
			if (this.qrVisible) {
				/* An <img> never runs scripts inside the SVG. */
				img.src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(this.qrSvg);
				img.style.display = '';
			}
			else {
				img.removeAttribute('src');
				img.style.display = 'none';
			}
		}
		else {
			this.qrVisible = false;
			warn.style.display = 'none';
			btn.style.display = 'none';
			img.removeAttribute('src');
			img.style.display = 'none';
		}
	},

	handleToggleQr: function() {
		if (!this.qrSvg)
			return;
		this.qrVisible = !this.qrVisible;
		this.syncQrView();
	},

	updateStatus: function(running, st) {
		var self = this;
		var reachable = running && st.name != null;
		var registered = reachable && st.logged === true;
		var row = function(id, value) {
			var node = self.node('gwc-' + id);
			if (node)
				setContent(node, value);
		};

		row('service', running ? badge(_('Running'), 'green') : badge(_('Not running'), 'red'));
		row('server', !reachable ? '-' :
			!registered ? badge(_('Not registered yet'), '#d08000') :
			st.online ? badge(_('Connected'), 'green') : badge(_('Connecting…'), '#d08000'));
		row('version', reachable ? '%s (%s/%s)'.format(st.version, st.os, st.arch) : '-');
		var runId = registered ? String(st.runId || '') : '';
		if (this.renderedRunId !== runId) {
			this.renderedRunId = runId;
			if (runId !== '') {
				row('id', [
					E('code', { 'style': 'margin-right:0.5em' }, [ maskId(runId) ]),
					E('button', {
						'type': 'button',
						'class': 'btn cbi-button',
						'click': function(ev) { copyText(runId, ev.currentTarget); }
					}, [ _('Copy') ])
				]);
			}
			else {
				row('id', '-');
			}
		}
		row('host', registered ? String(st.serverHost) : '-');
		row('uptime', reachable ? formatUptime(+st.uptime || 0) : '-');
		row('caps', reachable && Array.isArray(st.capabilities) ? st.capabilities.join(' ') : '-');

		var img = this.node('gwc-qr'),
		    hint = this.node('gwc-qr-hint');

		if (!img || !hint)
			return;

		if (registered && typeof(st.qrSvg) == 'string' && st.qrSvg != '') {
			if (this.qrSvg !== st.qrSvg) {
				this.qrSvg = st.qrSvg;
			}
			this.syncQrView();
			setContent(hint, [
				_('Scan this QR code with the OpenIoTHub app to add this gateway to your account.'),
				E('br'),
				E('a', { 'href': 'https://github.com/OpenIoTHub/OpenIoTHub', 'target': '_blank', 'rel': 'noreferrer' },
					[ _('Get the app') ])
			]);
		}
		else {
			this.qrSvg = null;
			this.syncQrView();
			setContent(hint, !running ? _('The gateway is not running. Enable it below, then press "Save & Apply".') :
				!reachable ? _('Waiting for the gateway to start…') :
				_('The gateway is asking the server for an identity. This needs Internet access; the QR code appears here as soon as it succeeds.'));
		}
	},

	updateLog: function(log) {
		var table = this.node('gwc-log'),
		    empty = this.node('gwc-log-empty'),
		    entries = Array.isArray(log.entries) ? log.entries : [];

		if (!table || !empty)
			return;

		/* keep the title row */
		while (table.lastElementChild && table.lastElementChild !== table.firstElementChild)
			table.removeChild(table.lastElementChild);

		/* type, target and error come from remote peers: only ever inserted as text nodes */
		entries.forEach(function(e) {
			table.appendChild(E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td' }, [ e.time > 0 ? new Date(e.time * 1000).toLocaleString() : '-' ]),
				E('td', { 'class': 'td' }, [ String(e.type) ]),
				E('td', { 'class': 'td', 'style': 'word-break:break-all' }, [ String(e.target) ]),
				E('td', { 'class': 'td', 'style': 'word-break:break-all' }, [
					e.ok ? badge(_('OK'), 'green') : badge(_('Failed') + (e.error ? ': ' + String(e.error) : ''), 'red')
				]),
				E('td', { 'class': 'td' }, [ String(e.count) ])
			]));
		});

		table.style.display = entries.length ? '' : 'none';
		empty.style.display = entries.length ? 'none' : '';
	},

	update: function(data) {
		this.updateStatus(isRunning(data[0]), data[1] || {});
		this.updateLog(data[2] || {});
	},

	handleReset: function() {
		var self = this;

		ui.showModal(_('Reset gateway identity'), [
			E('p', {}, [ _('This deletes the identity and login of this gateway and requests a new one. The gateway disappears from the account it was added to and must be added again with the new QR code.') ]),
			E('div', { 'class': 'right' }, [
				E('button', { 'class': 'btn', 'click': ui.hideModal }, [ _('Cancel') ]),
				' ',
				E('button', {
					'class': 'btn cbi-button-negative',
					'click': function() {
						ui.hideModal();
						return callReset().then(function() {
							self.qrSvg = null;
							self.qrVisible = false;
							self.renderedRunId = null;
							return self.fetchState();
						}).then(function(data) {
							self.update(data);
						}).catch(function(err) {
							ui.addNotification(null, E('p', {}, [ _('Reset failed: %s').format(err.message || err) ]));
						});
					}
				}, [ _('Reset') ])
			])
		]);
	},

	renderStatus: function() {
		var field = function(title, id) {
			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, [ title ]),
				E('td', { 'class': 'td left', 'id': 'gwc-' + id }, [ '-' ])
			]);
		};

		return E('div', { 'class': 'cbi-section' }, [
			E('h3', {}, [ _('Status') ]),
			E('div', { 'style': 'display:flex;flex-wrap:wrap;gap:1.5em;align-items:flex-start' }, [
				E('div', { 'style': 'flex:0 0 260px;max-width:100%;text-align:center' }, [
					E('p', {
						'id': 'gwc-qr-warn',
						'style': 'display:none;background:#fffaf0;border:1px solid #f0c36d;color:#b45309;padding:8px;border-radius:4px;font-size:0.9em;margin:0 0 8px'
					}, [ _('Do not share or leak this QR code; anyone with it may add or access your gateway.') ]),
					E('button', {
						'id': 'gwc-qr-toggle',
						'type': 'button',
						'class': 'btn cbi-button cbi-button-action',
						'style': 'display:none;margin-bottom:10px',
						'click': ui.createHandlerFn(this, 'handleToggleQr')
					}, [ _('Show QR code') ]),
					E('img', {
						'id': 'gwc-qr',
						'alt': _('QR code to add this gateway'),
						'width': 240,
						'height': 240,
						'style': 'display:none;background:#fff;padding:8px;border-radius:4px'
					}),
					E('p', { 'id': 'gwc-qr-hint' }, [ _('Collecting data…') ])
				]),
				E('div', { 'style': 'flex:1 1 320px;min-width:0' }, [
					E('table', { 'class': 'table' }, [
						field(_('Service'), 'service'),
						field(_('Server connection'), 'server'),
						field(_('Version'), 'version'),
						field(_('Gateway ID'), 'id'),
						field(_('Server'), 'host'),
						field(_('Uptime'), 'uptime'),
						field(_('Features'), 'caps')
					]),
					E('div', { 'class': 'right', 'style': 'margin-top:1em' }, [
						E('button', {
							'class': 'btn cbi-button-negative',
							'click': ui.createHandlerFn(this, 'handleReset')
						}, [ _('Reset gateway identity') ])
					])
				])
			])
		]);
	},

	renderLog: function() {
		return E('div', { 'class': 'cbi-section' }, [
			E('h3', {}, [ _('Access log') ]),
			E('div', { 'class': 'cbi-section-descr' }, [
				_('What the app recently asked this gateway to reach. Kept in memory only, cleared when the gateway restarts.')
			]),
			E('table', { 'class': 'table', 'id': 'gwc-log', 'style': 'display:none' }, [
				E('tr', { 'class': 'tr table-titles' }, [
					E('th', { 'class': 'th' }, [ _('Time') ]),
					E('th', { 'class': 'th' }, [ _('Type') ]),
					E('th', { 'class': 'th' }, [ _('Target') ]),
					E('th', { 'class': 'th' }, [ _('Result') ]),
					E('th', { 'class': 'th' }, [ _('Count') ])
				])
			]),
			E('p', { 'id': 'gwc-log-empty' }, [ E('em', {}, [ _('No access yet.') ]) ])
		]);
	},

	render: function(data) {
		var self = this, m, s, o;

		m = new form.Map('gateway-c', _('OpenIoTHub Gateway'),
			_('The gateway lets the OpenIoTHub app reach devices and services in this network from anywhere. Scan the QR code with the app to add this gateway, then add hosts and ports in the app.'));

		s = m.section(form.NamedSection, 'main', 'gateway-c');
		s.render = function() {
			return self.renderStatus();
		};

		s = m.section(form.NamedSection, 'main', 'gateway-c', _('Settings'));
		s.addremove = false;

		o = s.option(form.Flag, 'enabled', _('Enable'));
		o.default = '1';
		o.rmempty = false;

		o = s.option(form.MultiValue, 'disabled', _('Disabled features'),
			_('Features the gateway refuses to provide. Leave empty to provide everything.'));
		capabilities.forEach(function(c) {
			o.value(c[0], '%s (%s)'.format(c[1], c[0]));
		});
		o.optional = true;

		o = s.option(form.Flag, 'ipv6_listen', _('Accept direct IPv6 connections'),
			_('Lets the app connect straight to this gateway over IPv6. This entry has no authentication: anyone who can reach the port can use the gateway. The firewall must allow the port as well.'));
		o.default = '0';

		o = s.option(form.Flag, 'http_lan', _('Serve the built-in page to the network'),
			_('The gateway has its own page with the QR code and the access log. It has no login. When off, it only listens on this device and is shown here.'));
		o.default = '0';

		o = s.option(form.Value, 'http_port', _('Built-in page port'));
		o.datatype = 'port';
		o.placeholder = '34323';

		o = s.option(form.Value, 'grpc_port', _('Local discovery port'),
			_('The app uses this port to find and add this gateway inside the local network.'));
		o.datatype = 'port';
		o.placeholder = '55443';

		o = s.option(form.ListValue, 'log_level', _('Log level'),
			_('The log is written to the system log.'));
		o.value('debug', _('Debug'));
		o.value('info', _('Info'));
		o.value('warn', _('Warning'));
		o.value('error', _('Error'));
		o.default = 'info';

		s = m.section(form.NamedSection, 'main', 'gateway-c');
		s.render = function() {
			return self.renderLog();
		};

		return m.render().then(function(node) {
			self.root = node;
			self.update(data);

			poll.add(function() {
				return self.fetchState().then(function(fresh) {
					self.update(fresh);
				});
			}, 5);

			return node;
		});
	}
});
