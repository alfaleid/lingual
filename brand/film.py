import sys,os; from playwright.sync_api import sync_playwright
mode=sys.argv[1]
with sync_playwright() as p:
    b=p.chromium.launch(executable_path='/usr/bin/google-chrome'); pg=b.new_page(viewport={'width':1280,'height':720},device_scale_factor=1.25)
    pg.goto('file://' + __import__("os").path.abspath("demo.html") + ''); pg.evaluate("document.fonts.ready"); T=pg.evaluate('TOTAL'); print('total',T)
    if mode=='test':
        for i,t in enumerate((1.9,3.55,5.0,8.4,11.0,14.9,17.5)): pg.evaluate(f'render({t})'); pg.screenshot(path=f'/tmp/d{i}.png')
    else:
        os.makedirs('/tmp/film',exist_ok=True); n=int(T*25)
        for i in range(n): pg.evaluate(f'render({i/25})'); pg.screenshot(path=f'/tmp/film/{i:04d}.jpg',type='jpeg',quality=95)
        print(n)
    b.close()
