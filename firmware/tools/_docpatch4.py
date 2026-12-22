OLD = 'cb759547e2904bd844e158cb8066f204d7ca4c18563575757ed48272b79e238d'
NEW = 'aff353299d75a854f18fb6c5382b3ba3adcfa6108a6409a1842af5fb7c1c13a5'
paths = ['README.md', 'publish/fwstore/submission.md', 'publish/fwstore/index.html']
for p in paths:
    s = open(p, encoding='utf-8').read()
    o = s
    s = s.replace('789,376', '788,816').replace('854,912', '854,352')
    s = s.replace('0xc0b80', '0xc0950').replace('0x3f480', '0x3f6b0')
    s = s.replace(OLD, NEW)
    s = s.replace('cb759547\u2026b79e238d', 'aff35329\u20267c1c13a5')
    assert s != o, p
    open(p, 'w', encoding='utf-8', newline='').write(s)
print('docs ok')
