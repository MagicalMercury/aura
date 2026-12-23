#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
gh_issue_sync.py —— 本地 issues/{bugs,features}/*.md <-> GitHub Issues

格式依据：.github/ISSUE_TEMPLATE/{bug_report,feature_request}.yml
  · 章节与 issues/format/{Bug,Feature}_Format.md 一一对应 ⇒ 笔记正文可直接当 body
  · 标题前缀按模板：`[Bug] ` / `[Feature] `
  · 基础 label 按模板：bug / enhancement

幂等：issue body 里埋 `<!-- aura-id: bug-192 -->`，重复跑只 update。

用法：
  python scripts/gh_issue_sync.py                 # dry-run（默认）
  python scripts/gh_issue_sync.py --apply         # 执行（只同步"活着"的）
  python scripts/gh_issue_sync.py --apply --include-fixed   # 连已修的一起推（建 closed）
  python scripts/gh_issue_sync.py --apply --close-all       # 把已修的 issue 关闭
"""
import os, re, sys, json, glob, subprocess, argparse
from collections import Counter

sys.stdout.reconfigure(encoding='utf-8')

GH = r'D:\Program Files\GitHub CLI\gh.exe'
ROOT = r'D:\you\Aura'

LIVE = {'pending_fix', 'blocked', 'narrowed', 'cannot_reproduce', 'researching',
        'needs_review', 'planned', 'designing', 'in_progress', 'review',
        'pending_design'}
DONE = {'fixed', 'rejected'}

STATUS_COLOR = {
    'pending_fix': 'd73a4a', 'blocked': 'b60205', 'narrowed': 'fbca04',
    'cannot_reproduce': 'cfd3d7', 'researching': '1d76db', 'needs_review': '5319e7',
    'fixed': '0e8a16', 'rejected': 'ffffff',
}
SEV_COLOR = {'critical': 'b60205', 'high': 'd73a4a', 'medium': 'fbca04',
             'low': 'c2e0c6', 'P0': 'b60205', 'P1': 'd73a4a',
             'P2': 'fbca04', 'P3': 'c2e0c6'}


def run_gh(args, check=False):
    return subprocess.run([GH] + args, capture_output=True, text=True,
                          encoding='utf-8', errors='replace', cwd=ROOT)


def parse_frontmatter(lines):
    fm = {}
    if not lines or lines[0].strip() != '---':
        return fm, 0
    i, cur = 1, None
    while i < len(lines) and lines[i].strip() != '---':
        m = re.match(r'^([A-Za-z_]+):\s*(.*)$', lines[i])
        if m:
            cur = m.group(1)
            val = m.group(2).strip()
            fm.setdefault(cur, [])
            if val:
                fm[cur].append(val)
        elif cur and re.match(r'^\s+-\s+', lines[i]):
            fm[cur].append(re.sub(r'^\s+-\s+', '', lines[i]).strip())
        i += 1
    return fm, i + 1


def aura_id_of(fname):
    m = re.match(r'((?:bug|feature)-\d+)', fname)
    return m.group(1) if m else None


def progress_verdict(aid):
    """读 `<aid>*-progress.md` 的 current_step，判断该 feature 是否已实际完成。

    ⚠️ 血泪（2026-12-13）：feature 主文件的 `status:` 常年不更新（feature-10/20/21
    都写着 designing，实际早已完成）⇒ **绝不能只信主文件 status**。
    `-progress.md` 是长任务的进度锚点，才是真实进度。
    """
    for p in glob.glob(os.path.join(ROOT, 'issues/features',
                                    '*%s*progress*.md' % aid)):
        try:
            t = open(p, encoding='utf-8').read()
        except Exception:
            continue
        m = re.search(r'^current_step:\s*(.+)$', t, re.M)
        if m and re.search(r'已完成|全部完成|收官|全绿|完成（待|收口补批', m.group(1)):
            return 'finished'
    return None


def collect():
    items = []
    for kind, pat in (('bug', 'issues/bugs/*.md'), ('feature', 'issues/features/*.md')):
        for p in sorted(glob.glob(os.path.join(ROOT, pat))):
            fname = os.path.basename(p)
            # `*-progress.md` 是长任务的**进度锚点**，不是 issue 本身 ⇒ 跳过
            if '-progress' in fname:
                continue
            aid = aura_id_of(fname)
            if not aid:
                continue
            lines = open(p, encoding='utf-8').read().splitlines()
            fm, body_start = parse_frontmatter(lines)
            # 正文标题（用于 issue 标题的描述部分）
            desc = ''
            for ln in lines[body_start:]:
                if ln.startswith('# '):
                    desc = ln[2:].strip()
                    desc = re.sub(r'^\[\s*[xX ]?\]\s*', '', desc)
                    break
            # 正文：跳过 frontmatter，并把 `# [ ] bug-x —— ...` 降为二级标题
            body_lines = lines[body_start:]
            while body_lines and not body_lines[0].strip():
                body_lines.pop(0)
            if body_lines and body_lines[0].startswith('# '):
                h = body_lines[0][2:].strip()
                h = re.sub(r'^\[\s*[xX]?\s*\]\s*', '', h)   # 去掉 `[ ]` / `[x]`（GitHub 用 open/closed 表达）
                body_lines[0] = '## ' + h
            status = [s for s in fm.get('status', []) if s]
            # feature：进度锚点说完成了 ⇒ 覆盖主文件的陈旧 status
            if kind == 'feature':
                if progress_verdict(aid) == 'finished':
                    status = ['finished']
            sev = [s for s in fm.get('severity', [])] or fm.get('priority', [])
            items.append({
                'kind': kind, 'path': p, 'aura_id': aid,
                'title': render_title(kind, aid, desc),
                'status': status, 'severity': [s for s in sev if s],
                'module': ', '.join(fm.get('module', [])),
                'sub_module': ', '.join(fm.get('sub_module', [])),
                'discover_date': ', '.join(fm.get('discover_date', [])),
                'related': ', '.join(fm.get('related_issues', [])),
                'tags': ', '.join(fm.get('tags', [])),
                'body': render_body(fm, body_lines, aid),
            })
    return items


def clean_title(desc):
    """清洗 Obsidian 笔记标题里的格式标记，保留语义描述。"""
    t = desc
    t = re.sub(r'^【标题】\s*', '', t)              # 纯占位前缀
    t = re.sub(r'\[\s*[xX]?\s*\]\s*', '', t)       # 任意位置的 [ ] / [x]
    t = re.sub(r'\*\*主标题：\s*', '', t)           # Obsidian 强调标记
    t = t.replace('**', '')
    t = re.sub(r'\s+', ' ', t).strip()
    t = t.strip('。，,.;；')
    if len(t) > 110:                                # GitHub 标题宜短
        t = t[:110].rstrip() + '…'
    return t


def render_title(kind, aid, desc):
    """按模板前缀 + 清洗后的笔记标题；缺描述时退化到 aid。"""
    prefix = '[Bug] ' if kind == 'bug' else '[Feature] '
    t = clean_title(desc) if desc else ''
    if not t:
        return prefix + aid
    return prefix + t


def render_body(fm, body_lines, aid):
    meta = []
    def put(k, v):
        if v:
            meta.append('| %s | %s |' % (k, v))
    put('module', ', '.join(fm.get('module', [])))
    put('sub_module', ', '.join(fm.get('sub_module', [])))
    put('severity', ', '.join(fm.get('severity', [])))
    put('priority', ', '.join(fm.get('priority', [])))
    put('status', ', '.join(fm.get('status', [])))
    put('discover_date', ', '.join(fm.get('discover_date', [])))
    put('related_issues', ', '.join(fm.get('related_issues', [])))
    put('tags', ', '.join(fm.get('tags', [])))
    out = ['## 元数据', '', '| 字段 | 值 |', '| :--- | :--- |'] + meta
    out += ['', '> 本 issue 由 `scripts/gh_issue_sync.py` 从本地笔记同步；'
                '本地笔记是完整版（含全部实测证据与行号坐标）。', '', '---', '']
    out += body_lines
    out += ['', '<!-- aura-id: %s -->' % aid]
    return '\n'.join(out)


def fetch_existing():
    p = run_gh(['issue', 'list', '--state', 'all', '--limit', '1000',
                '--json', 'number,state,title,body'])
    if p.returncode != 0:
        raise RuntimeError('列出 issue 失败: ' + (p.stderr or '')[:300])
    out = {}
    for x in json.loads(p.stdout or '[]'):
        m = re.search(r'<!--\s*aura-id:\s*([\w-]+)\s*-->', x.get('body') or '')
        if m:
            out[m.group(1)] = {'number': x['number'], 'state': x['state']}
    return out


def ensure_labels(want):
    p = run_gh(['label', 'list', '--limit', '200', '--json', 'name'])
    have = set()
    if p.returncode == 0:
        try:
            have = {x['name'] for x in json.loads(p.stdout or '[]')}
        except Exception:
            pass
    for name, color in want.items():
        if name in have:
            continue
        r = run_gh(['label', 'create', name, '--color', color])
        print('  label %-24s %s' % (name, 'created' if r.returncode == 0 else 'FAIL'))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--apply', action='store_true')
    ap.add_argument('--include-fixed', action='store_true')
    ap.add_argument('--close-all', action='store_true')
    ap.add_argument('--only', default=None, help='只处理指定 aura-id（如 bug-191；可用逗号分隔多个）')
    args = ap.parse_args()

    items = collect()
    if args.only:
        wanted_ids = {s.strip() for s in args.only.split(',') if s.strip()}
        items = [it for it in items if it['aura_id'] in wanted_ids]
    wanted, skipped = [], []
    for it in items:
        st = set(it['status'])
        if st & LIVE:
            it['want'] = 'OPEN'; wanted.append(it)
        elif st & DONE:
            if args.include_fixed:
                it['want'] = 'CLOSED'; wanted.append(it)
            else:
                skipped.append(it)
        else:
            skipped.append(it)

    print('=== 扫描 ===')
    print('本地笔记 %d   待同步 %d   跳过 %d' % (len(items), len(wanted), len(skipped)))
    if skipped:
        c = Counter(s for it in skipped for s in (it['status'] or ['(无)']))
        print('跳过: ' + ', '.join('%s=%d' % (k, v) for k, v in c.most_common()))

    existing = fetch_existing()
    print('GitHub 已有 aura 标记 issue: %d' % len(existing))

    print('\n=== 计划 ===')
    for it in wanted:
        ex = existing.get(it['aura_id'])
        act = ('EXIST #%d' % ex['number']) if ex else 'CREATE'
        print('  %-12s %-11s -> %-6s  %s' % (it['aura_id'], act, it['want'], it['title']))

    if args.close_all:
        print('\n=== 关闭已修 issue 的计划 ===')
        for aid, ex in sorted(existing.items()):
            st = next((set(it['status']) for it in items if it['aura_id'] == aid), set())
            if st & DONE and ex['state'] != 'CLOSED':
                print('  CLOSE #%d %s' % (ex['number'], aid))

    if not args.apply:
        print('\n[dry-run] 未改动。加 --apply 执行。')
        return

    print('\n=== 执行 ===')
    # 动态收集：本地出现过的所有 status / severity 都要有对应 label，
    # 否则 `gh issue create --label X` 会直接失败（label 必须已存在）。
    want_labels = {}
    for it in items:
        for s in it['status']:
            want_labels['status:' + s] = STATUS_COLOR.get(s, 'ededed')
        for s in it['severity']:
            want_labels['sev:' + s] = SEV_COLOR.get(s, 'ededed')
    ensure_labels(want_labels)

    tmpdir = os.path.join(ROOT, 'scripts', '_tmp')
    os.makedirs(tmpdir, exist_ok=True)
    bodyfile = os.path.join(tmpdir, '_gh_body.md')

    for it in wanted:
        with open(bodyfile, 'w', encoding='utf-8') as f:
            f.write(it['body'])
        labels = ['bug' if it['kind'] == 'bug' else 'enhancement']
        labels += ['status:' + s for s in it['status']]
        labels += ['sev:' + s for s in it['severity'] if s in SEV_COLOR]
        largs = []
        for L in dict.fromkeys(labels):
            largs += ['--label', L]
        ex = existing.get(it['aura_id'])
        if ex is None:
            r = run_gh(['issue', 'create', '--title', it['title'],
                        '--body-file', bodyfile] + largs)
            if r.returncode != 0:
                print('  CREATE-FAIL %s %s' % (it['aura_id'], (r.stderr or '')[:160]))
                continue
            num = (r.stdout or '').strip().rsplit('/', 1)[-1]
            print('  CREATED %-12s #%s' % (it['aura_id'], num))
            if it['want'] == 'CLOSED':
                cr = run_gh(['issue', 'close', num, '--reason', 'completed'])
                if cr.returncode == 0:
                    print('          closed #%s' % num)
                else:
                    print('          CLOSE-FAIL %s %s' % (it['aura_id'], (cr.stderr or '')[:160]))
        else:
            num = str(ex['number'])
            # ⚠️ `gh issue edit` **不支持** `--label`（只有 create 支持），
            #    只能用 --add-label / --remove-label ⇒ 先查现状再算差集。
            cur = run_gh(['issue', 'view', num, '--json', 'labels',
                          '--jq', '[.labels[].name]'])
            cur_labels = set()
            if cur.returncode == 0:
                try:
                    cur_labels = set(json.loads(cur.stdout or '[]'))
                except Exception:
                    pass
            target = set(dict.fromkeys(labels))
            add = target - cur_labels
            # 状态/严重度 label 以本地为准：本地没有的旧值要移除
            stale = {L for L in cur_labels
                     if (L.startswith('status:') or L.startswith('sev:'))} - target
            largs = []
            for L in sorted(add):
                largs += ['--add-label', L]
            for L in sorted(stale):
                largs += ['--remove-label', L]
            r = run_gh(['issue', 'edit', num, '--title', it['title'],
                        '--body-file', bodyfile] + largs)
            if r.returncode != 0:
                print('  UPDATE-FAIL %s %s' % (it['aura_id'], (r.stderr or '')[:160]))
                continue
            print('  UPDATED %-12s #%s' % (it['aura_id'], num))
            if it['want'] == 'CLOSED' and ex['state'] != 'CLOSED':
                cr = run_gh(['issue', 'close', num, '--reason', 'completed'])
                if cr.returncode == 0:
                    print('          closed #%s' % num)
                else:
                    print('          CLOSE-FAIL %s %s' % (it['aura_id'], (cr.stderr or '')[:160]))

    if args.close_all:
        for aid, ex in sorted(existing.items()):
            st = next((set(it['status']) for it in items if it['aura_id'] == aid), set())
            if st & DONE and ex['state'] != 'CLOSED':
                run_gh(['issue', 'close', str(ex['number']), '--reason', 'completed'])
                print('  CLOSED #%d %s' % (ex['number'], aid))

    print('\n完成。')


if __name__ == '__main__':
    main()
