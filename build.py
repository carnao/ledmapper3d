# Rigenera index.html e ledmapper.htm inserendo src/recon.js in src/app.html
s = open('src/app.html').read(); r = open('src/recon.js').read()
assert '</script' not in r
out = s.replace('/*RECON*/', r)
for f in ('index.html', 'ledmapper.htm'):
    open(f, 'w').write(out)
