# LED Mapper 3D

Web app per fare la mappatura 3D dei LED di WLED direttamente dallo smartphone, sullo stile di [marimapper](https://github.com/TheMariday/marimapper).

L'app accende i LED uno alla volta tramite l'API JSON di WLED, li individua con la fotocamera e, da più viste, ricostruisce le posizioni 3D (structure-from-motion con bundle adjustment, tutto nel browser, senza dipendenze).

## Uso

1. Inserisci l'IP di WLED e premi **Connetti**.
2. **Avvia fotocamera**, stanza buia, esposizione bassa, telefono fermo.
3. **Scansiona** 4–8 viste spostandoti di 20–40° attorno ai LED (stesso zoom e orientamento).
4. **Ricostruisci**, controlla con **Prova onda** e scarica il CSV (`index,x,y,z,xn,yn,zn,error`, come marimapper).

## Come aprirla

- **GitHub Pages (HTTPS):** la fotocamera funziona subito. Per raggiungere WLED (HTTP in rete locale) serve un Chrome recente che supporti *Local Network Access*: concedi il permesso "dispositivi sulla rete locale" quando richiesto.
- **Dalla memoria di WLED:** carica `ledmapper.htm` da `http://IP-WLED/edit`, poi in Chrome sul telefono aggiungi `http://IP-WLED` a `chrome://flags/#unsafely-treat-insecure-origin-as-secure` e apri `http://IP-WLED/ledmapper.htm`.

## Usare la mappa negli effetti di WLED

- **Effetti 2D (WLED standard):** nella sezione 5 dell'app scegli una proiezione (cilindrica per alberi e spirali, frontale per forme piatte) e premi *Carica su WLED e riavvia*: viene installata una `ledmap.json` e tutti gli effetti 2D seguono la forma reale.
- **Effetti 3D:** compila WLED con l'usermod in [`wled-usermod/map3d`](wled-usermod/map3d): aggiunge 5 effetti che usano le coordinate x, y, z (piano, onde sferiche, rumore 3D, rotazione, livello audio).

## Sviluppo

Il codice sta in `src/` (`app.html` interfaccia, `recon.js` ricostruzione). `python3 build.py` rigenera `index.html` e `ledmapper.htm`.
