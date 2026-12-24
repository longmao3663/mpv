'use strict';
// Cinema Config V5 rendering with Windows HDR210 live configuration.
const $=s=>document.querySelector(s),esc=x=>String(x??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
let lang=localStorage.getItem('cinema-lang')||'zh',schema,rows={},saved,draft,defaults,page='ident',search='',busy=false,showHelp=new Set(),fall=50,srcPeak=1000,subpage=0;
const tr=(a,b)=>lang==='zh'?a:b, title=r=>tr(r.zh,r.en);
const groups=[['devices','设备','Devices'],['processing','图像处理','Processing'],['scaling','缩放算法','Scaling algorithms'],['rendering','渲染','Rendering']];
const navPages=()=>schema.pages.filter(p=>p.id!=='hdradv');
const navTitle=p=>p.id==='ident'?tr('设备与配置','Devices & profiles'):p.id==='hdr'?'HDR':title(p);
const transport = import('/hdr210.js');
let connected = false, refreshing = false, authenticating = false;

async function api(path, _body, signal) {
  const bridge = await transport;
  const snapshot = await bridge.request('config', 'GET', undefined, signal);
  if (path === 'display-info') {
    return {...snapshot.display, output: snapshot.output, filter: snapshot.active_filter,
      request: snapshot.values, fallback: snapshot.hdr_fallback};
  }
  return bridge.configuration(snapshot, rows, tr);
}

function accept(config, keepDraft = false) {
  saved = config;
  defaults = Object.fromEntries(Object.entries(saved.metadata)
    .filter(([, field]) => field.writable).map(([key, field]) => [key, field.default]));
  if (!keepDraft) draft = structuredClone(saved.settings);
  connected = true;
}

async function describe(error) {
  const bridge = await transport;
  if (error.current) accept(bridge.configuration(error.current, rows, tr));
  return bridge.errorText(error, tr);
}

function promptToken() {
  if (authenticating) return;
  authenticating = true;
  const dialog = modal(tr('访问令牌', 'Access token'),
    `<form class="manage-form"><label>${tr('输入 mpv 显示的令牌', 'Enter the token shown by mpv')}<input name="token" type="password" autocomplete="off" required></label><button class="primary" type="submit">${tr('连接', 'Connect')}</button></form>`);
  dialog.addEventListener('close', () => { authenticating = false; });
  dialog.querySelector('form').addEventListener('submit', async event => {
    event.preventDefault();
    (await transport).setToken(new FormData(event.target).get('token'));
    dialog.close();
    await connect();
  });
}
function dirty(){return !!saved && Object.keys(draft).some(k=>writable(k)&&draft[k]!==saved.settings[k])}
function toast(msg,error=false){$('.toast')?.remove();let n=document.createElement('div');n.className='toast'+(error?' error':'');n.setAttribute('role','status');n.textContent=msg;document.body.append(n);setTimeout(()=>n.remove(),4500)}
async function connect() {
  try {
    const bridge = await transport;
    const [catalog, snapshot] = await Promise.all([bridge.request('schema'), bridge.request('config')]);
    schema = bridge.configureCatalog(catalog, snapshot);
    rows = Object.fromEntries(schema.pages.flatMap(p => p.rows.map(r => [r.key, r])));
    accept(bridge.configuration(snapshot, rows, tr));
    render();
  } catch (error) {
    $('#app').innerHTML = `<main class="loading">${tr('暂时无法连接播放器', 'The player is unavailable')}<br><button id="retry">${tr('重试', 'Retry')}</button></main>`;
    $('#retry').onclick = connect;
    if (error.code === 'token_required') promptToken();
  }
}

async function refreshLive() {
  if (!saved || refreshing || busy || dirty() || document.querySelector('dialog[open]') ||
      document.activeElement?.matches('input, textarea, select')) return;
  refreshing = true;
  const initial = saved;
  try {
    const latest = await api('config');
    if (busy || dirty() || saved !== initial || document.querySelector('dialog[open]') ||
        document.activeElement?.matches('input, textarea, select')) return;
    const next = latest.raw, previous = saved.raw;
    const redraw = !connected || next.instance !== previous.instance || next.revision !== previous.revision ||
      next.status !== previous.status || next.hdr_fallback !== previous.hdr_fallback ||
      next.display?.dxgi?.['processing-path'] !== previous.display?.dxgi?.['processing-path'] ||
      next.display?.dxgi?.['mapping-primaries'] !== previous.display?.dxgi?.['mapping-primaries'] ||
      next.target?.primaries !== previous.target?.primaries ||
      next.output?.primaries !== previous.output?.primaries ||
      latest.devices[0].name !== saved.devices[0].name ||
      latest.raw.source !== saved.raw.source ||
      next.fields.some((field, i) => {
        const before = previous.fields[i];
        return !before || field.effect !== before.effect || field.actual !== before.actual ||
          field.inactive_reason !== before.inactive_reason;
      });
    accept(latest);
    if (redraw) render();
  } catch (error) {
    if (busy || saved !== initial) return;
    if (error.code === 'player_busy') return;
    if (connected) { connected = false; render(); }
    if (error.code === 'token_required') promptToken();
  } finally {
    refreshing = false;
  }
}

const shaderMode = 'tone map HDR using pixel shaders';
const autoMode = 'let madVR decide';
const passMode = 'passthrough HDR to display';
function modeDTM() {
  const policy = draft['hdr.mode'];
  return draft['hdr210.mapping_mode'] !== 'mpv' &&
    (policy === shaderMode || policy === autoMode && saved.raw.hdr_path !== 'passthrough');
}
function writable(key) { return saved?.metadata[key]?.writable === true; }
function dependency(key) {
  const field = saved.metadata[key];
  if (!field) return true;
  const name = field.key, get = native => draft[saved.nativeKeys[native]];
  const reference = saved.raw.reference_output, split = get('mapping_mode') === 'split';
  const policy = get('hdr.mode');
  if (name === 'hdr.mode') return reference;
  if (name === 'hdr.output') return reference || policy !== shaderMode;
  if (name === 'hdr.metadata') return reference || split || ![autoMode, passMode].includes(policy);
  if (name === 'gamma') return !reference;
  if (['calibration_curve', 'ictcp_degamma', 'calibration.prim'].includes(name))
    return get('calibration_mode') !== 'calibrated' || name === 'calibration.prim' && reference;
  if (['gamma_enable', 'gamma_transfer', 'gamma_target_value'].includes(name)) {
    const outputChanged = ['hdr.mode', 'hdr.output', 'hdr210.mapping_mode']
      .some(setting => draft[setting] !== saved.settings[setting]);
    const pq = outputChanged
      ? get('mapping_mode') !== 'mpv' && policy === shaderMode && get('hdr.output')
      : ['passthrough', 'mapped-hdr10'].includes(saved.raw.hdr_path);
    return reference || pq || name !== 'gamma_enable' && !get('gamma_enable') ||
      name === 'gamma_target_value' && get('gamma_transfer') !== 'power';
  }
  if (['smooth_motion_enabled','smooth_motion_mode'].includes(name))
    return split || name === 'smooth_motion_mode' && !get('smooth_motion_enabled');
  if (field.ictcp && get('tone_mapping_mode') !== 0) return true;
  if (name === 'hdr_highlight_recovery_strength') return get('hdr_highlight_recovery') === 0;
  if (['contrast_limit_enabled','contrast_limit_min','contrast_limit_max'].includes(name))
    return get('contrast_recovery') === 0 || name !== 'contrast_limit_enabled' && !get('contrast_limit_enabled');
  if (['shadow_adaptive','shadow_adaptive_percent','shadow_adaptive_nits'].includes(name))
    return get('shadow_recovery') === 0 || name !== 'shadow_adaptive' && !get('shadow_adaptive');
  const width = get('native_out_w'), height = get('native_out_h'), native4k = get('native_work_4k');
  if (name === 'follow_window') return native4k || get('luma_down') !== 11;
  if (['luma_down','luma_down_linear','luma_down_antiring','ssim_antibloat'].includes(name)) {
    const luma = get('luma_down');
    return native4k || width === 3840 && height === 2160 ||
      name === 'ssim_antibloat' && !(luma >= 64 && luma <= 71);
  }
  if (name === 'finalstep') {
    const size = ['1589x894','1920x1080','1767x994','2407x1354','3840x2160'].includes(width + 'x' + height) ||
      native4k && width >= 16 && width <= 3840 && height >= 16 && height <= 2160;
    return !reference || get('smooth_motion_enabled') && !split ||
      ![8,10].includes(get('output_bit_depth')) || get('gamma') !== 2.2 || !size;
  }
  return false;
}
function disabled(key) { return !connected || busy || !writable(key) || dependency(key); }
const friendlyOptions={'tone map HDR using pixel shaders':'像素着色器映射','let madVR decide':'自动决定','passthrough HDR to display':'HDR 透传','tone map HDR using external 3DLUT':'外部 3D LUT 映射','50% (recommended)':'50%（推荐）','balanced':'均衡','disabled':'禁用','enabled':'启用','disable calibration controls':'禁用校准','calibrate by using yCMS':'使用 yCMS 校准','calibrate by using external 3DLUT files':'外部 3D LUT 校准','this display is already calibrated':'显示器已校准'};
function optionLabel(v){return lang==='zh'?(friendlyOptions[v]||v):v}

function help(row) {
  if (row.key === 'hdradv.cr' && saved.metadata[row.key]?.choices) {
    return tr('使用播放器的 0–16 档对比度恢复。0 关闭，启用时需要至少 1 ms 的曲线历史窗口。',
      'Uses the player’s contrast recovery levels 0–16. Level 0 disables the effect. Other levels require at least 1 ms of curve history.');
  }
  return tr(row.desc, row.english);
}

function pickerLabel(key, value) {
  const native = saved.metadata[key]?.choices?.find(([id]) => id === value);
  if (!native) return optionLabel(value);
  const [zh, en] = native[1].split(' / ');
  const label = tr(zh, en ?? zh);
  return /^(properties|calibration|gamma|hdr210)\./.test(key) || key === 'hdr.mode'
    ? label : label + ' (' + value + ')';
}

function processingLabel(path) {
  const labels = {
    native: tr('mpv 原生', 'Native mpv'), passthrough: tr('HDR10 透传', 'HDR10 passthrough'),
    'mapped-sdr': tr('HDR210 映射 · SDR', 'HDR210 mapped · SDR'),
    'mapped-hdr10': tr('HDR210 映射 · HDR10', 'HDR210 mapped · HDR10'),
    'sdr-reference': tr('固定 SDR 参考', 'Fixed SDR reference'),
  };
  return labels[path] ?? path;
}

function fallbackLabel(reason) {
  const reasons = {
    'source-not-hdr10': tr('当前片源无法透传 HDR10。', 'The source is ineligible for HDR10 passthrough.'),
    'display-hdr10-unavailable': tr('当前显示链路无法输出 HDR10。', 'The active display path cannot output HDR10.'),
    'swapchain-hdr10-rejected': tr('交换链未接受 HDR10。', 'The swap chain rejected HDR10.'),
    'swapchain-sdr-rejected': tr('交换链未接受 BT.709 SDR。', 'The swap chain rejected BT.709 SDR.'),
    'swapchain-wide-sdr-rejected': tr('交换链未接受 BT.2020 SDR。', 'The swap chain rejected BT.2020 SDR.'),
    'passthrough-render-failed': tr('透传渲染失败。', 'Passthrough rendering failed.'),
    'mapped-render-failed': tr('HDR210 呈现失败。', 'HDR210 presentation failed.'),
  };
  return reasons[reason] ?? reason;
}

function displayInfoRow(label, value, unit = '') {
  const text = value == null ? tr('mpv 未提供', 'Unavailable in mpv')
    : typeof value === 'string' && value ? value : JSON.stringify(value);
  return `<div><dt>${esc(label)}</dt><dd>${esc(text)}${typeof value === 'number' && unit ? ' ' + unit : ''}</dd></div>`;
}

function applicationLabel(effect) {
  return ({
    applied: tr('呈现已确认', 'Confirmed in presentation'),
    configured: tr('已配置到活动滤镜', 'Configured on the active filter'),
    pending: tr('等待当前呈现', 'Waiting for presentation'),
    inactive: tr('当前未生效', 'Inactive in current playback'),
    unavailable: tr('当前不可用', 'Unavailable in current playback'),
    failed: tr('应用失败', 'Application failed'),
  })[effect];
}

function fieldReadback(meta) {
  const value = item => item == null ? '—' : typeof item === 'boolean'
    ? (item ? tr('开', 'On') : tr('关', 'Off')) : String(item);
  return [
    [tr('已保存', 'Saved'), value(meta.saved_value)],
    [tr('实际', 'Actual'), meta.actual == null ? applicationLabel(meta.effect)
      : value(meta.actual) + (meta.actual_option ? ' · ' + meta.actual_option : '') + ' · ' + applicationLabel(meta.effect)],
  ].map(([label, detail]) => `${esc(label)} · ${esc(detail)}`).join('<br>');
}

function displayInfoContent(info) {
  const {'video-target-params': target, ...properties} = info.properties ?? {};
  const {'target-peak': peak, ...options} = info.options ?? {};
  const {'max-luma': targetPeak, ...targetProperties} = target ?? {};
  const labels = {
    'display-names': tr('显示器名称', 'Display names'),
    'display-width': tr('显示宽度', 'Display width'),
    'display-height': tr('显示高度', 'Display height'),
    'display-fps': tr('刷新率', 'Refresh rate'),
    'estimated-display-fps': tr('估算刷新率', 'Estimated refresh rate'),
    'current-vo': tr('当前视频输出', 'Current video output'),
    'current-gpu-context': tr('当前图形后端', 'Current GPU context'),
  };
  const reading = displayInfoRow(tr('显示峰值亮度（target-peak）', 'Display peak brightness (target-peak)'), peak, 'nit') +
    displayInfoRow(tr('渲染目标峰值亮度（max-luma）', 'Render target peak brightness (max-luma)'), targetPeak, 'nit');
  const dxgi = info.dxgi;
  const ranges = [tr('自动','Auto'), tr('有限范围','Limited'), tr('全范围','Full')];
  const warnings = [];
  if (info.fallback) warnings.push(info.fallback);
  if (dxgi?.['signal-fallback']) warnings.push(fallbackLabel(dxgi['signal-fallback']));
  if (dxgi?.['requested-bits'] && dxgi['requested-bits'] !== dxgi['effective-bits'])
    warnings.push(tr('交换链不支持请求的量化精度。', 'The requested precision is unavailable on this swap chain.'));
  if (dxgi?.['requested-levels'] && dxgi['requested-levels'] !== dxgi['effective-levels'])
    warnings.push(tr('交换链未接受请求的 RGB 电平。', 'The swap chain did not accept the requested RGB levels.'));
  if (dxgi?.['hdr-requested'] && ![12, 14].includes(dxgi['swapchain-color-space']))
    warnings.push(tr('交换链未协商到 HDR10 PQ。', 'HDR10 PQ is unavailable on this swap chain.'));
  const device = dxgi ? `<h3>DXGI</h3><dl class="display-info-values">${[
    [tr('请求 HDR 处理','Requested HDR processing'), info.request?.['hdr.mode'] ? optionLabel(info.request['hdr.mode']) : null],
    [tr('请求映射信号','Requested mapped signal'), info.request?.['hdr.output'] ? 'HDR10' : 'SDR'],
    [tr('有效处理','Effective processing'), processingLabel(dxgi['processing-path'])],
    [tr('有效 HDR210 映射色域','Effective HDR210 mapping gamut'), dxgi['mapping-primaries']],
    [tr('分屏 mpv 原生峰值（nit）','Native split peak (nit)'), dxgi['native-peak']],
    [tr('分屏 mpv 原生目标色域','Native split target gamut'), dxgi['native-primaries']],
    [tr('分屏 mpv 原生传递函数','Native split target transfer'), dxgi['native-transfer']],
    [tr('请求输出精度','Requested precision'), dxgi['requested-bits'] || 'Auto'],
    [tr('呈现量化精度','Quantization'), dxgi['effective-bits'] || null],
    [tr('请求 RGB 电平','Requested RGB levels'), ranges[dxgi['requested-levels']]],
    [tr('D3D11 交换链格式','D3D11 swap chain format'), dxgi['swapchain-format']],
    [tr('交换链位深','Swap chain depth'), dxgi['swapchain-bpc'] || null],
    [tr('交换链色彩空间 / 范围','Swap chain color space / range'), dxgi['swapchain-signal']],
    [tr('显示器报告的位深','Monitor-reported depth'), dxgi['monitor-bpc'] || null],
    [tr('Windows 桌面路径报告的色彩空间 / 范围','Windows desktop path color space / range'), dxgi['monitor-signal']],
    [tr('交换链 HDR 元数据','Swap chain HDR metadata'), dxgi['metadata-state']],
    [tr('元数据母版峰值（nit）','Metadata mastering peak (nit)'), dxgi['metadata-mastering-peak'] || null],
    [tr('额外 Gamma 已应用','Gamma processing applied'), dxgi['gamma-applied']],
  ].map(([label, value]) => displayInfoRow(label, value)).join('')}</dl>
    ${warnings.map(message => `<p class="note">${esc(message)}</p>`).join('')}` : '';
  return `<dl class="display-info-values">${reading}${Object.entries(properties).map(([key, value]) =>
    displayInfoRow(labels[key] ?? key, value)).join('')}</dl>
    ${device}
    ${target ? `<h3>video-target-params</h3><dl class="display-info-values">${Object.entries(targetProperties)
      .map(([key, value]) => displayInfoRow(key, value)).join('')}</dl>` : ''}
    <h3>${tr('mpv 显示配置', 'mpv display options')}</h3>
    <dl class="display-info-values">${Object.entries(options).map(([key, value]) =>
      displayInfoRow('--' + key, value)).join('')}</dl>
    ${info.output ? `<h3>video-out-params</h3><dl class="display-info-values">${Object.entries(info.output).map(([key, value]) => displayInfoRow(key, value)).join('')}</dl>` : ''}
    ${info.filter ? `<h3>madvr-hdr210</h3><dl class="display-info-values">${Object.entries(info.filter).map(([key, value]) => displayInfoRow(key, value)).join('')}</dl>` : ''}`;
}

async function showDisplayInfo() {
  const dialog = modal(tr('显示器信息', 'Display information'),
    `<div class="display-info" aria-busy="true"><p class="note">${tr('正在读取 mpv…', 'Reading mpv…')}</p></div>`);
  const content = dialog.querySelector('.display-info');
  try {
    const info = await api('display-info', undefined, AbortSignal.timeout?.(3000));
    if (dialog.open) content.innerHTML = displayInfoContent(info);
  } catch {
    if (dialog.open) content.textContent = tr('暂时无法读取显示器信息', 'Display information is unavailable');
  } finally {
    content.removeAttribute('aria-busy');
  }
}
function field(r) {
  const k = r.key, v = draft[k], meta = saved.metadata[k];
  const dis = disabled(k), d = dis ? ' disabled' : '', id = 'f-' + k;
  const min = meta?.min ?? r.min, max = meta?.max ?? r.max;
  const availability = meta ? (meta.writable ? '' : tr('当前值 · 网页只读', 'Current value · read-only on the web')) :
    tr('当前播放器未提供对应值', 'No corresponding value from the current player');
  let control, slider = '';
  if (r.type === 'b') {
    control = meta ? `<input class="switch" id="${id}" data-key="${k}" type="checkbox" ${v ? 'checked' : ''}${d}>` :
      `<span id="${id}" title="${esc(availability)}">—</span>`;
  } else if (r.type === 's') {
    control = `<button type="button" class="picker-trigger" id="${id}" data-picker="${k}" aria-haspopup="dialog" title="${esc(v == null ? availability : pickerLabel(k, v))}"${d}><span>${esc(v == null ? '—' : pickerLabel(k, v))}</span><b>⌄</b></button>`;
  } else if (r.type === 'n') {
    const step = meta?.step ?? (meta?.writable ? 1 : r.step || 'any');
    control = `<input id="${id}" data-key="${k}" type="number" inputmode="decimal" ${min !== undefined ? `min="${min}" max="${max}"` : ''} step="${meta?.kind === 'number' ? 'any' : step}" value="${esc(v)}" placeholder="—"${d}>`;
    if (Number.isFinite(min) && Number.isFinite(max)) {
      slider = `<div class="sliderline"><span>${min}</span><input type="range" aria-label="${esc(title(r))}" data-range="${k}" min="${min}" max="${max}" step="${step === 'any' ? 1 : step}" value="${esc(v ?? min)}"${d}><span>${max}</span></div>`;
    }
  } else if (r.type === 'a') {
    control = `<textarea id="${id}" data-key="${k}" placeholder="—"${d}>${esc(v)}</textarea>`;
  } else {
    control = `<input id="${id}" data-key="${k}" value="${esc(v)}" placeholder="—"${d}>`;
  }
  const show = showHelp.has(k);
  return `<div class="field${dis ? ' disabled' : ''}${slider ? ' has-range' : ''}"><label for="${id}">${esc(title(r))}${show && lang === 'zh' ? `<small class="native-label">${esc(r.en)}</small>` : ''}</label><div class="fieldval">${control}</div><button class="helpbutton" data-help="${k}" aria-label="${tr('参数说明','Parameter help')}">?</button>${slider}<p class="fieldhelp" id="h-${k}" ${show ? '' : 'hidden'}>${lang === 'zh' ? `<strong>${esc(r.en)}</strong><br>` : ''}${esc(help(r))}${availability ? `<br>${esc(availability)}` : ''}${dis && meta?.inactive_reason ? `<br>${esc(meta.inactive_reason)}` : ''}${meta?.writable && Number.isFinite(min) && Number.isFinite(max) ? `<br>${tr('范围','Range')} · ${min}–${max} ${esc(meta.unit)}` : ''}${meta ? '<br>' + fieldReadback(meta) : ''}</p></div>`;
}

function signalSummary() {
  return processingLabel(saved.raw.display?.dxgi?.['processing-path']) ?? saved.raw.status;
}
function gamutSummary() {
  const dxgi = saved.raw.display?.dxgi;
  const gamut = dxgi?.mapped && dxgi['mapping-primaries'];
  return gamut || (saved.raw.target?.primaries ?? saved.raw.output?.primaries ??
    tr('未报告色域', 'Gamut unavailable'));
}
function profileSummary(profile) {
  const peak = profile.default_peak;
  const dtn = profile.default_overrides?.controller_target_multiplier ?? 50;
  return peak == null ? (profile.filename ?? '') : `${tr('默认', 'Default')} ${peak} nit · DTN ${dtn} · ${profile.filename}`;
}
function card(h,b){return `<section class="card">${h?`<h2>${h}</h2>`:''}${b}</section>`}
function hdrPlot(){let peak=draft['hdr.dpl'],ncl=draft['hdradv.ncl']||peak,dt=draft['hdradv.dtn'],target=ncl+2*fall*dt/100,xmax=Math.max(peak,srcPeak,target),X=x=>46+x/xmax*270,Y=y=>169-y/peak*138;let ticks='';for(let i=0;i<=4;i++)ticks+=`<path d="M46 ${Y(peak*i/4)}H316" stroke="#c6d2e1"/><text x="40" y="${Y(peak*i/4)+3}" text-anchor="end">${Math.round(peak*i/4)}</text><text x="${X(xmax*i/4)}" y="185" text-anchor="middle">${Math.round(xmax*i/4)}</text>`;let curve=d=>{let t=Math.max(peak,ncl+2*fall*d/100),p=Math.min(srcPeak,t);return Array.from({length:81},(_,i)=>{let x=xmax*i/80,y=peak*Math.min(1,x/Math.max(peak,p));return `${i?'L':'M'}${X(x)} ${Y(y)}`}).join(' ')};return `<svg class="plot" viewBox="0 0 340 207" role="img" aria-label="${tr('示意亮度曲线','Illustrative luminance curve')}">${ticks}<path d="M46 25V169H316" fill="none" stroke="#8493a1"/><path d="${curve(40)}" fill="none" stroke="#b77713" stroke-dasharray="4 4"/><path d="${curve(100)}" fill="none" stroke="#785aca" stroke-dasharray="4 4"/><path d="${curve(dt)}" fill="none" stroke="#0679c9" stroke-width="2.5"/><text x="46" y="13">${tr('输出 nit','Output nit')}</text><text x="316" y="201" text-anchor="end">${tr('输入 nit','Input nit')}</text></svg><div class="microtext">${tr('蓝色：当前；金色：DTN 40；紫色：DTN 100','Blue: current; gold: DTN 40; violet: DTN 100')}</div><div class="formatline"><span>${tr('历史模型目标值','Historical model target')}</span><strong>${Math.round(target)} nit</strong></div>`}
function hdrLab(){return card(tr('亮度映射实验室','Luminance lab'),`<div id="hdrplot">${hdrPlot()}</div><label>${tr('模拟片源峰值','Source peak')} <select data-sim="src">${[400,1000,2000,4000].map(v=>`<option ${v===srcPeak?'selected':''}>${v}</option>`).join('')}</select></label><label>FALL · ${tr('模拟帧平均亮度','Frame average')} <b id="fallval">${fall}</b> nit<input type="range" min="0" max="250" step="5" value="${fall}" data-sim="fall"></label><p class="note">${tr('历史教学模型 T = NCL + 2 × FALL × DTN / 100；0 采用 DPL。图形仅示意线性压缩，未实现真实 madVR 曲线、场景限制及修正。模拟数据不保存。','Historical teaching model; NCL 0 uses DPL. Linear compression illustration only; not actual madVR curve. Simulation values are not saved.')}</p>`)}
function gamutPlot(){let gs=[['BT.709','#b77713',[[.64,.33],[.3,.6],[.15,.06]]],['P3-D65','#785aca',[[.68,.32],[.265,.69],[.15,.06]]],['BT.2020','#0679c9',[[.708,.292],[.17,.797],[.131,.046]]]];if(draft['hdradv.custom'])gs.push(['Custom','#26394d',['r','g','b'].map(c=>[draft['hdradv.'+c+'x'],draft['hdradv.'+c+'y']])]);let X=x=>35+x*330,Y=y=>275-y*330;return `<svg class="plot" viewBox="0 0 340 300">${Array.from({length:9},(_,i)=>`<path d="M${X(i/10)} 12V275 M35 ${Y(i/10)}H299" stroke="#c6d2e1"/><text x="${X(i/10)}" y="289" text-anchor="middle">${(i/10).toFixed(1)}</text><text x="30" y="${Y(i/10)+3}" text-anchor="end">${(i/10).toFixed(1)}</text>`).join('')}${gs.map(([n,c,p])=>`<polygon points="${p.map(([x,y])=>`${X(x)},${Y(y)}`).join(' ')}" stroke="${c}" fill="${c}" fill-opacity=".03" stroke-width="${n==='Custom'?2.6:1.3}"/>`).join('')}<circle cx="${X(.3127)}" cy="${Y(.329)}" r="3" fill="#25364c"/><text x="${X(.3127)+6}" y="${Y(.329)}">D65</text></svg><div class="legend">${gs.map(([n,c])=>`<span><i class="swatch" style="background:${c}"></i> ${n}</span>`).join('')}</div>`}
const hdrAdvancedSheets = [
  ['动态亮度', 'Dynamic', ['hdradv.dtne','hdradv.dtn','hdradv.nopeak','hdradv.avgen','hdradv.avg','hdradv.ncl','hdradv.fall']],
  ['曲线 / 色域', 'Curve / gamut', ['hdradv.custom',...['r','g','b'].flatMap(c=>['hdradv.'+c+'x','hdradv.'+c+'y']),'hdradv.curve','hdradv.punch','hdradv.customcurve','hdradv.curvedata','hdradv.nd','hdradv.d20','hdradv.d50','hdradv.d100','hdradv.d200','hdradv.d400','hdradv.d800','hdradv.flickrisk']],
  ['高光', 'Highlights', ['hdradv.detail','hdradv.sky','hdradv.maxwidth','hdradv.skymin','hdradv.skymax','hdradv.cr','hdradv.sr','hdradv.clip','hdradv.clipn','hdradv.clip4k','hdradv.stim']],
  ['场景 / 时域', 'Scene / temporal', ['hdradv.scapl','hdradv.scpercent','hdradv.scnits','hdradv.m2low','hdradv.m1hi','hdradv.m1','hdradv.m2','hdradv.adjsc','hdradv.hstm','hdradv.hstmmin','hdradv.hstmmax','hdradv.nobright','hdradv.nodark','hdradv.flick','hdradv.flickms','hdradv.srlimit','hdradv.srpct','hdradv.srnits']],
  ['亮度图示', 'Luminance lab', []],
];
function selected(){return schema.pages.find(p=>p.id===page)}
function sheets() {
  const basic = schema.pages.find(p => p.id === 'hdr').rows.map(row => row.key);
  return [['基础', 'Basic', basic], ...hdrAdvancedSheets];
}
function hdrContent(){let ss=sheets(),sh=ss[subpage]||ss[0];return `<div class="sheet"><div class="sheethead"><div class="sheet-tabs" role="tablist" aria-label="HDR sheets">${ss.map((s,i)=>`<button role="tab" aria-selected="${i===subpage}" data-sub="${i}" class="${i===subpage?'active':''}">${tr(s[0],s[1])}</button>`).join('')}</div><div class="sheetstep"><button data-sub="${Math.max(0,subpage-1)}" ${subpage===0?'disabled':''} aria-label="Previous sheet">‹</button><button data-sub="${Math.min(ss.length-1,subpage+1)}" ${subpage===ss.length-1?'disabled':''} aria-label="Next sheet">›</button></div></div><div class="sheetbody" role="tabpanel">${subpage!==0?`<div class="hdrcontext"><span>DPL <b>${esc(draft['hdr.dpl'])} nit</b></span><span>DTN <b>${esc(draft['hdradv.dtn'])}</b></span></div>`:''}${subpage===ss.length-1?hdrLab():`<div class="columns"><div class="stack">${card('',sh[2].map(k=>field(rows[k])).join(''))}</div>${subpage===2?card('CIE 1931 · xy',gamutPlot()):''}</div>`}</div></div>`}
function pageContent(){if(page==='ident')return deviceContent();if(page==='hub')return hubContent();if(page==='hdr')return hdrContent();let p=selected();return `<div class="stack">${card('',(page==='properties'?listRow(tr('显示器信息','Display information'),'','data-action="display-info" aria-haspopup="dialog"','','display-info-link'):'')+p.rows.map(field).join(''))}${page==='calibration'?card('CIE 1931 · xy',gamutPlot()+`<p class="note">${tr('标准原色参考图，不代表实际信号格式。','Standard primaries reference, not the actual signal format.')}</p>`):''}</div>`}
function hubContent(){let q=search.trim().toLowerCase();return `<div class="stack"><input id="search" placeholder="${tr('搜索画质参数','Search picture settings')}" value="${esc(search)}" aria-label="Search">${q?card(tr('搜索结果','Results'),schema.pages.filter(p=>p.id!=='ident'&&!p.disabled).flatMap(p=>p.rows.map(r=>({...r,section:p.id}))).filter(r=>[r.key,r.zh,r.en].join(' ').toLowerCase().includes(q)).map(r=>`<button class="result" data-page="${r.section}" data-keyjump="${r.key}"><span>${esc(title(r))}</span><small>${esc(r.key)}</small>›</button>`).join('')||tr('没有匹配项','No matches')):groups.map(([id,a,b])=>`<section class="listgroup"><h2>${tr(a,b)}</h2><div class="listcard">${navPages().filter(p=>p.id!=='ident'&&p.group===id).map(p=>listRow(navTitle(p),'',`data-page="${p.id}"${p.disabled?' disabled':''}`)).join('')}</div></section>`).join('')}</div>`}
function currentDevice(){return saved.devices.find(d=>d.id===saved.device_id)}
function currentProfile(){return currentDevice().profiles.find(p=>p.id===saved.profile_id)}
const icons={monitor:'<rect x="3" y="4" width="18" height="13" rx="2"/><path d="M8 21h8m-4-4v4"/>',sliders:'<path d="M4 7h16M4 17h16"/><circle cx="9" cy="7" r="3" fill="currentColor"/><circle cx="15" cy="17" r="3" fill="currentColor"/>',settings:'<path d="M5 4v16m7-16v16m7-16v16"/><circle cx="5" cy="9" r="2.5" fill="currentColor"/><circle cx="12" cy="15" r="2.5" fill="currentColor"/><circle cx="19" cy="8" r="2.5" fill="currentColor"/>',import:'<path d="M12 3v12m-5-5 5 5 5-5M4 15v5h16v-5"/>',export:'<path d="M12 16V4m-5 5 5-5 5 5M4 15v5h16v-5"/>',file:'<path d="M6 3h8l4 4v14H6zM14 3v5h4M9 12h6m-6 4h6"/>'};
function icon(n){return n?`<span class="rowicon ${n}"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">${icons[n]}</svg></span>`:''}
function listRow(label,right,attrs,ico='',cls=''){return `<button class="listrow ${cls}" ${attrs}>${icon(ico)}<span class="rowlabel">${esc(label)}</span>${right?`<span class="rowright">${right}</span>`:''}<span class="chev" aria-hidden="true">›</span></button>`}
function deviceContent(){let d=currentDevice(),p=currentProfile(),m=modeDTM(),g=gamutSummary(),sig=signalSummary();return `<div class="stack home"><div class="listcard">${listRow(tr('显示设备','Display device'),`<strong>${esc(d.name)}</strong><small>${esc(d.type)}</small>`,'data-action="choose-device"','monitor','device-row')}${listRow(tr('画质配置','Picture profile'),`<strong>${esc(p.name)}</strong><small>${m?esc(draft['hdr.dpl'])+' nit · ':''}${esc(g)}</small><small>${esc(sig)}</small>`,'data-action="choose-profile"','sliders','profile-row')}</div><div class="listcard">${listRow(tr('编辑画质参数','Edit picture settings'),'','data-page="hub"','settings')}</div><section class="listgroup"><h2>${tr('配置文件','Configuration files')}</h2><div class="listcard">${listRow(tr('导入 JSON','Import JSON'),'','data-action="import"','import')}${listRow(tr('导出 JSON','Export JSON'),'','data-action="export"','export')}${listRow(tr('查询当前配置','View saved configuration'),'','data-action="query"','file')}</div></section><input id="import" type="file" accept=".json,application/json" hidden><p class="home-note">${tr('当前配置文件','Current profile file')} · ${esc(p.filename)}</p></div>`}
function modal(heading,body){let d=document.createElement('dialog');d.className='option-sheet';d.innerHTML=`<div class="option-head"><h2>${esc(heading)}</h2><button data-close aria-label="Close">×</button></div>${body}`;document.body.append(d);d.addEventListener('close',()=>d.remove());d.addEventListener('click',e=>{if(e.target===d||e.target.closest('[data-close]'))d.close()});d.showModal();return d}
async function saveDraft() {
  const bridge = await transport;
  const changes = Object.fromEntries(Object.keys(draft)
    .filter(key => writable(key) && draft[key] !== saved.settings[key])
    .map(key => [saved.metadata[key].key, draft[key]]));
  if (!Object.keys(changes).length) return [];
  const result = await bridge.saveFields(saved.raw, changes);
  accept(bridge.configuration(result, rows, tr));
  return Object.values(result.effects ?? {});
}
function askDirty(){if(!dirty())return Promise.resolve('clean');return new Promise(resolve=>{let choice='cancel',d=modal(tr('有未保存的修改','Unsaved changes'),`<p class="note">${tr('切换前是否保存当前配置？','Save current profile before continuing?')}</p><div class="option-list"><button data-decision="save" class="primary">${tr('保存并继续','Save and continue')}</button><button data-decision="discard">${tr('放弃修改','Discard changes')}</button><button data-decision="cancel">${tr('取消','Cancel')}</button></div>`);d.addEventListener('click',e=>{let b=e.target.closest('[data-decision]');if(b){choice=b.dataset.decision;d.close()}});d.addEventListener('close',()=>resolve(choice),{once:true})})}
async function queryConfiguration() {
  try {
    const config = await api('config');
    const profile = config.raw.profile;
    const data = JSON.stringify(config.raw.saved_values, null, 2);
    const path = config.raw.display?.dxgi?.['processing-path'];
    const actual = config.raw.source ? processingLabel(path) ?? config.raw.status :
      tr('等待视频', 'Waiting for video');
    const fields = config.raw.fields.map(field => displayInfoRow(field.title,
      applicationLabel(field.effect) + (field.actual == null ? '' : ' · ' + String(field.actual)))).join('');
    const dialog = modal(tr('查询当前配置','Current picture profile'),
      `<p class="note">${esc(tr(profile.name, profile.name_en ?? profile.name))} · ${esc(profile.filename)} · R${config.revision}</p>
      <p class="note">${tr('有效处理', 'Effective processing')} · ${esc(actual)}</p>
      <div class="query-actions"><button data-copy>${tr('复制 JSON','Copy JSON')}</button><button data-sync>${tr('同步已保存配置','Reload saved profile')}</button></div>
      <pre class="code" tabindex="0">${esc(data)}</pre>
      <details><summary>${tr('逐项生效状态', 'Application by setting')}</summary><dl class="display-info-values">${fields}</dl></details>`);
    dialog.querySelector('[data-copy]').onclick = async () => {
      try {
        await navigator.clipboard.writeText(data);
        toast(tr('已复制','Copied'));
      } catch {
        const range = document.createRange();
        range.selectNodeContents(dialog.querySelector('pre'));
        getSelection().removeAllRanges();
        getSelection().addRange(range);
      }
    };
    dialog.querySelector('[data-sync]').onclick = async () => {
      dialog.close();
      if (busy) return;
      busy = true;
      try {
        const choice = await askDirty();
        if (choice === 'cancel') return;
        if (choice === 'save') await saveDraft();
        accept(await api('config'));
        render();
      } catch (error) {
        toast(await describe(error), true);
        render();
      } finally {
        busy = false;
        footer();
      }
    };
  } catch (error) {
    toast(await describe(error), true);
  }
}
async function operation(action, params = {}) {
  if (busy || !connected) return false;
  busy = true;
  footer();
  try {
    const decision = await askDirty();
    if (decision === 'cancel') return false;
    if (decision === 'save') await saveDraft();
    const bridge = await transport;
    const snapshot = await bridge.profileAction(saved.raw, action, params);
    accept(bridge.configuration(snapshot, rows, tr));
    toast(tr('配置已更新','Configuration updated'));
    return true;
  } catch (error) {
    toast(await describe(error), true);
    return false;
  } finally {
    busy = false;
    render();
  }
}
function manageList(isDev,editing=false){let d=currentDevice(),p=currentProfile(),list=isDev?saved.devices:d.profiles,active=isDev?d.id:p.id;let dlg=modal(isDev?tr('显示设备','Display devices'):tr('画质配置','Picture profiles'),`<div class="option-list compact-list">${list.map(x=>`<button data-id="${esc(x.id)}" class="${x.id===active?'chosen':''}"><span><strong>${esc(x.name)}</strong>${isDev?`<small>${x.profiles.length} ${tr('套配置','profiles')}</small>`:x.filename?`<small>${esc(profileSummary(x))}</small>`:''}</span><b>${x.id===active?'✓':''}</b></button>`).join('')}</div><div class="sheet-actions">${editing?`<button data-manage="${isDev?'edit-device':'rename-profile'}">${tr('编辑当前名称','Edit current name')}</button>${isDev?'':`<button data-manage="copy-profile">${tr('复制当前配置','Duplicate current profile')}</button>`}<button class="danger" data-manage="${isDev?'delete-device':'delete-profile'}" ${list.length<=1?'disabled':''}>${tr('删除当前项目','Delete current item')}</button><button data-manage="${isDev?'choose-device':'choose-profile'}">${tr('完成','Done')}</button>`:`<button data-manage="${isDev?'new-device':'new-profile'}" class="add-action">＋ ${isDev?tr('添加设备','Add device'):tr('另存画质配置','Save picture profile as')}</button><button data-manage="${isDev?'manage-device':'manage-profile'}">${isDev?tr('管理设备','Manage devices'):tr('管理配置','Manage profiles')}</button>`}</div>`);dlg.addEventListener('click',async e=>{let b=e.target.closest('[data-id],[data-manage]');if(!b||b.disabled)return;if(b.dataset.manage){dlg.close();manage(b.dataset.manage);return}if(b.dataset.id===active){if(!editing)dlg.close();return}let id=b.dataset.id;dlg.close();await operation('switch',isDev?{device_id:id}:{device_id:d.id,profile_id:id});if(editing)manageList(isDev,true)})}
async function manage(a,imported=null){let d=currentDevice(),p=currentProfile();if(a==='import'){toast(tr('当前播放器不支持网页导入配置。','The current player cannot import profiles through this page.'),true);return}if(a==='query')return queryConfiguration();if(['new-device','edit-device','rename-profile','delete-device','delete-profile'].includes(a)){toast(tr('当前播放器不支持此操作。','This action is unavailable in the current player.'),true);return}if(['choose-device','choose-profile','manage-device','manage-profile'].includes(a)){manageList(a.endsWith('device'),a.startsWith('manage'));return}let isDev=a.endsWith('device'),edit=a==='edit-device',rename=a==='rename-profile',copy=a==='copy-profile',imp=a==='import-profile';let heading=({'new-device':tr('添加设备','Add device'),'edit-device':tr('编辑设备','Edit device'),'rename-profile':tr('重命名配置','Rename profile'),'copy-profile':tr('复制配置','Duplicate profile'),'import-profile':tr('导入为新配置','Import as new profile')})[a]||tr('另存画质配置','Save picture profile as');let initial=edit?d.name:rename?p.name:copy?p.name+' '+tr('副本','copy'):imp?imported.name:'';let dlg=modal(heading,`<form class="manage-form"><label>${tr('名称','Name')}<input name="name" maxlength="40" required value="${esc(initial)}" placeholder="${isDev?'Display 2':'Cinema HDR'}"></label>${isDev?`<label>${tr('设备类型','Device type')}<select name="type">${rows['ident.type'].value.map(x=>`<option ${x===d.type&&edit?'selected':''}>${esc(x)}</option>`).join('')}</select></label>`:''}${imp?`<p class="note">${tr('作为独立配置保存，原配置不变。请复核峰值亮度、色域及校准。','Saved separately; review peak luminance, gamut and calibration.')}</p>`:''}<button class="primary" type="submit">${tr('确认','Confirm')}</button></form>`);dlg.querySelector('form').addEventListener('submit',async e=>{e.preventDefault();let f=new FormData(e.target),params={name:f.get('name')};if(isDev)params.type=f.get('type');if(imp)params.settings=imported.settings;else if(!isDev&&!rename)params.copy=copy;dlg.close();await operation(copy?'new_profile':a.replace('-','_'),params)})}
function openPicker(key) {
  if (disabled(key)) return;
  const row = rows[key];
  const choices = saved.metadata[key]?.choices ?? row.value.map(value => [value, value]);
  const dialog = document.createElement('dialog');
  dialog.className = 'option-sheet';
  dialog.setAttribute('aria-label', title(row));
  const entries = choices.map(([value], index) => {
    const chosen = value === draft[key];
    return `<button data-choice="${index}" class="${chosen ? 'chosen' : ''}"><span>${esc(pickerLabel(key, value))}</span><b>${chosen ? '✓' : ''}</b></button>`;
  });
  for (const unavailable of saved.metadata[key]?.unavailable ?? []) {
    const [zh, en] = unavailable.split(' / ');
    entries.push(`<button disabled><span>${esc(tr(zh, en ?? zh))}</span><small>${tr('不可用','Unavailable')}</small></button>`);
  }
  dialog.innerHTML = `<div class="option-head"><div><small>${esc(row.en)}</small><h2>${esc(title(row))}</h2></div><button data-close aria-label="${tr('关闭','Close')}">×</button></div><p class="option-help">${esc(help(row))}</p><div class="option-list">${entries.join('')}</div>`;
  document.body.append(dialog);
  dialog.addEventListener('close', () => {
    dialog.remove();
    document.getElementById('f-' + key)?.focus({preventScroll:true});
  });
  dialog.addEventListener('click', event => {
    const choice = event.target.closest('[data-choice]');
    if (choice) {
      draft[key] = choices[Number(choice.dataset.choice)][0];
      dialog.close();
      render();
    } else if (event.target === dialog || event.target.closest('[data-close]')) {
      dialog.close();
    }
  });
  dialog.showModal();
  dialog.querySelector('.chosen')?.scrollIntoView({block:'nearest'});
}
function updateLive(){footer();if($('#hdrplot'))$('#hdrplot').innerHTML=hdrPlot();let c=$('.hdrcontext');if(c)c.innerHTML=`<span>DPL <b>${esc(draft['hdr.dpl'])} nit</b></span><span>DTN <b>${esc(draft['hdradv.dtn'])}</b></span>`;}
function footer(){if(!$('#save'))return;let changed=dirty();$('.footer').classList.toggle('dirty',changed||busy);$('#save').disabled=busy||!connected||!changed;$('#undo').disabled=busy||!changed;$('#saveinfo').textContent=busy?tr('处理中…','Working…'):!connected?tr('暂时无法连接播放器','Player disconnected'):changed?tr('未保存的修改','Unsaved changes'):tr('当前配置已保存','Configuration saved')}
function render(){let scroll=$('.content')?.scrollTop||0;document.documentElement.lang=lang==='zh'?'zh-CN':'en';let p=selected(),heading=page==='hub'?tr('画质设置','Picture settings'):navTitle(p);$('#app').innerHTML=`<div class="shell"><header class="top"><button class="back" data-page="${page==='hub'?'ident':'hub'}" ${page==='ident'?'hidden':''} aria-label="${tr('返回','Back')}">‹</button><div class="brand"><span>CINEMA <b>CONFIG</b><small>madVR · STUDIO</small></span></div><button class="language" data-action="lang">${lang==='zh'?'EN':'中文'}</button></header><main class="content"><div class="heading"><div><h1>${esc(heading)}</h1>${page==='ident'?'':`<p class="crumb">${esc(currentDevice().name)} / ${esc(currentProfile().name)}</p>`}</div>${p&&page!=='ident'?`<button class="page-more" data-action="page-more" aria-label="${tr('更多','More')}">···</button>`:''}</div>${pageContent()}</main><footer class="footer"><div id="saveinfo" class="saveinfo"></div><div class="actions"><button id="undo" data-action="undo">${tr('撤销','Revert')}</button><button id="save" class="primary" data-action="save">${tr('保存','Save')}</button></div></footer></div>`;footer();$('.content').scrollTop=scroll;let t=$('.sheet-tabs'),a=$('.sheet-tabs .active');if(t&&a)t.scrollLeft=Math.max(0,a.offsetLeft-t.offsetLeft-8)}
function go(p,k){page=p==='hdradv'?'hdr':p;subpage=p==='hdradv'?1:0;if(k&&page==='hdr')subpage=Math.max(0,sheets().findIndex(s=>s[2].includes(k)));search='';render();$('.content').scrollTop=0;}
async function download() {
  const current = (await api('config')).raw;
  const url = URL.createObjectURL(new Blob([JSON.stringify(current.saved_values, null, 2)], {type: 'application/json'}));
  const link = document.createElement('a');
  link.href = url;
  link.download = current.profile.filename;
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}
$('#app').addEventListener('click',async e=>{let b=e.target.closest('button,[data-action]');if(!b||b.disabled||!schema)return;if(b.dataset.picker){openPicker(b.dataset.picker);return}if(b.dataset.page){let k=b.dataset.keyjump;go(b.dataset.page,k);if(k){let f=document.getElementById('f-'+k);f?.scrollIntoView({block:'center'});f?.focus()}return}if(b.dataset.sub!==undefined){subpage=Number(b.dataset.sub);render();$('.content').scrollTop=0;return}if(b.dataset.help){let k=b.dataset.help,h=document.getElementById('h-'+k);if(showHelp.has(k)){showHelp.delete(k);h.hidden=true}else{showHelp.add(k);h.hidden=false}return}let a=b.dataset.action;if(a==='display-info'){showDisplayInfo();return}if(busy)return;try{if(['choose-device','choose-profile','query','import'].includes(a)){manage(a);return}if(a==='page-more'){let dlg=modal(tr('本页操作','Page actions'),`<div class="option-list"><button data-reset>${tr('恢复本页默认参数','Reset this page')}</button></div>`);dlg.querySelector('[data-reset]').onclick=()=>{dlg.close();if(confirm(tr('恢复本页应用初始值？','Reset this page?'))){for(let k of (page==='hdr'?sheets()[subpage][2]:selected().rows.map(r=>r.key)))if(writable(k))draft[k]=defaults[k];render()}}}else if(a==='lang'){lang=lang==='zh'?'en':'zh';localStorage.setItem('cinema-lang',lang);accept((await transport).configuration(saved.raw,rows,tr),true);render()}else if(a==='undo'){draft=structuredClone(saved.settings);render()}else if(a==='save'){busy=true;render();const effects=await saveDraft();busy=false;render();if(effects.includes('failed'))toast(tr('已保存，播放器应用失败。','Saved, but player application failed.'),true);else if(effects.includes('unavailable'))toast(tr('已保存，当前交换链未接受请求。','Saved. The current swap chain did not accept the request.'),true);else if(effects.includes('inactive'))toast(tr('已保存，当前未生效。','Saved. The current playback has not applied the value.'));else if(effects.includes('pending') || effects.includes('configured'))toast(tr('已保存，可通过显示器信息核对呈现结果。','Saved. Check Display information for the effective output.'));else toast(tr('已保存，播放器确认已应用。','Saved and applied by the player.'))}else if(a==='export'){await download();toast(tr('已导出已保存配置','Exported saved profile'))}}catch(e){busy=false;const message=await describe(e);render();toast(message,true)}});
$('#app').addEventListener('input',e=>{let t=e.target;if(t.id==='search'){search=t.value;let pos=t.selectionStart;render();$('#search').focus();$('#search').setSelectionRange(pos,pos)}else if(t.dataset.range){let k=t.dataset.range;draft[k]=Number(t.value);document.getElementById('f-'+k).value=t.value;updateLive()}else if(t.dataset.sim==='fall'){fall=Number(t.value);$('#fallval').textContent=fall;$('#hdrplot').innerHTML=hdrPlot()}else if(t.dataset.key&&['t','a'].includes(rows[t.dataset.key].type)){draft[t.dataset.key]=t.value;footer()}else if(t.dataset.key&&t.type==='number'&&t.value!==''&&t.validity.valid){draft[t.dataset.key]=Number(t.value);let sl=$(`[data-range="${t.dataset.key}"]`);if(sl){sl.value=t.value;sl.nextElementSibling.textContent=sl.max}updateLive()}});
$('#app').addEventListener('keydown',e=>{if(e.target.id==='search'&&e.key==='Enter'){e.preventDefault();e.target.blur()}});
$('#app').addEventListener('focusin',e=>{let k=e.target.dataset.key;if(k){let h=document.getElementById('h-'+k);if(h)h.hidden=false}});$('#app').addEventListener('focusout',e=>{let k=e.target.dataset.key;if(k&&!showHelp.has(k))document.getElementById('h-'+k).hidden=true});
$('#app').addEventListener('change', function(event) {
  const control = event.target;
  if (control.dataset.sim === 'src') {
    srcPeak = Number(control.value);
    $('#hdrplot').innerHTML = hdrPlot();
  } else if (control.dataset.key && writable(control.dataset.key)) {
    if (control.type === 'checkbox') {
      draft[control.dataset.key] = control.checked;
      render();
      return;
    }
    if (!control.validity.valid || control.value === '') {
      toast(tr('无效输入','Invalid input'), true);
      render();
      return;
    }
    draft[control.dataset.key] = control.valueAsNumber;
    updateLive();
  }
});
window.addEventListener('beforeunload',e=>{if(saved&&dirty()){e.preventDefault();e.returnValue=''}});connect();setInterval(refreshLive,3000);
