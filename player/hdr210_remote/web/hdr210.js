'use strict';

let token = location.hash.slice(1);
if (token) history.replaceState(null, '', location.pathname + location.search);

const messages = {
  config_conflict: ['播放器配置已更新，已同步当前值。', 'The player configuration changed. Current values were reloaded.'],
  unsupported_parameter: ['当前播放器未接入此参数。', 'This parameter is unavailable in this player.'],
  unsupported_hdr_lut: ['外部 HDR 3DLUT 尚未接入。', 'External HDR 3DLUT processing is unavailable.'],
  unsupported_action: ['当前播放器不支持此操作。', 'This action is unavailable in the current player.'],
  out_of_range: ['数值超出允许范围。', 'The value is outside the allowed range.'],
  invalid_combination: ['请检查饱和度偏移总和与曲线历史窗口。', 'Check the combined saturation offset and the curve history window.'],
  invalid_profile: ['配置名称无效。', 'Invalid profile name.'],
  duplicate_name: ['已有同名配置。', 'A profile with this name already exists.'],
  unknown_profile: ['找不到此画质配置。', 'This picture profile no longer exists.'],
  profile_unreadable: ['画质配置无法读取。', 'The picture profile could not be read.'],
  profile_limit: ['自定义预设数量已达上限。', 'The custom profile limit has been reached.'],
  player_busy: ['播放器正在处理另一条请求。', 'The player is handling another request.'],
  player_timeout: ['播放器响应超时，请核对当前值。', 'The player timed out. Check the current values.'],
  save_failed: ['无法保存配置文件。', 'The profile could not be saved.'],
};

export function setToken(value) {
  token = value.trim();
}

export function errorText(error, tr) {
  const message = messages[error.code];
  return message ? tr(...message) : error.message;
}

export async function request(path, method = 'GET', body, signal) {
  const headers = {};
  if (token) headers.Authorization = 'Bearer ' + token;
  if (body !== undefined) headers['Content-Type'] = 'application/json';
  const payload = body === undefined ? undefined : JSON.stringify(body);
  for (let attempt = 0; ; attempt++) {
    const response = await fetch('/api/' + path, {method, headers, signal, body: payload});
    const data = await response.json();
    if (response.ok) return data;
    // The native service rejects busy requests before forwarding them to Lua.
    if (data.error === 'player_busy' && attempt < 3) {
      await new Promise(resolve => setTimeout(resolve, 120));
      continue;
    }
    const error = new Error(data.error || String(response.status));
    error.code = data.error;
    error.current = data.current;
    throw error;
  }
}

export function context(snapshot) {
  return {instance: snapshot.instance, profile_id: snapshot.profile.id, revision: snapshot.revision};
}

const fieldKey = field => field.v5_key ?? 'hdr210.' + field.key;

export function configureCatalog(catalog, snapshot) {
  const rows = Object.fromEntries(catalog.pages.flatMap(page => page.rows.map(row => [row.key, row])));
  const extensions = [];
  for (const field of snapshot.fields) {
    const key = fieldKey(field);
    const type = field.choices ? 's' : field.kind === 'boolean' ? 'b' : 'n';
    if (rows[key]) {
      rows[key].type = type;
      continue;
    }
    extensions.push({key, type, zh: field.label, en: field.original,
      desc: 'HDR210 实际使用的配置参数。', english: 'Configuration used by HDR210.'});
  }
  if (extensions.length) {
    catalog.pages.push({id:'hdr210-advanced', group:'rendering',
      zh:'HDR210 扩展与验证', en:'HDR210 extensions and diagnostics', rows:extensions});
  }
  return catalog;
}

export function configuration(snapshot, rows, tr) {
  const settings = {};
  const metadata = {};
  const nativeKeys = {};
  for (const field of snapshot.fields) {
    const key = fieldKey(field);
    const row = rows[key];
    if (!row) continue;
    const value = snapshot.values[field.key];
    settings[key] = value;
    metadata[key] = field;
    nativeKeys[field.key] = key;
  }
  const display = snapshot.display?.properties?.['display-names'];
  const name = Array.isArray(display) && display.length ? display.join(' / ') :
    tr('当前 mpv 显示设备', 'Current mpv display');
  const profiles = snapshot.profiles.map(profile => ({
    ...profile, name: tr(profile.name, profile.name_en ?? profile.name),
  }));
  return {
    raw: snapshot, settings, metadata, nativeKeys, revision: snapshot.revision,
    device_id: 'mpv', profile_id: snapshot.profile.id,
    devices: [{id: 'mpv', name, type: snapshot.display?.properties?.['current-vo'], profiles}],
  };
}

export function saveFields(snapshot, changes) {
  return request('config', 'PATCH', {...context(snapshot), changes});
}

export function profileAction(snapshot, action, params) {
  switch (action) {
    case 'switch':
      return request('profiles/select', 'POST', {...context(snapshot), target: params.profile_id});
    case 'new_profile':
      return request('profiles', 'POST', {...context(snapshot), name: params.name});
    default:
      throw Object.assign(new Error('unsupported_action'), {code: 'unsupported_action'});
  }
}
