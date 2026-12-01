For setup you need a supabase account

open new project
copy supabase secret key and paste it , copy your project url and paste it to settings

and then run the schema.sql on sql editor
and thats it take your build stub and run on the pc that you want to proxy it


DISCLAIMER: THIS TOOL IS DESIGNED TO PERSONAL USE AND DO NOT USE ON DEVICES THAT YOU DONT HAVE PERMISSIONS ON IT. IM NOT RESPONSIABLE FOR BAD USAGE OF THIS TOOL

---

## Setup / Portable dağıtımı

```bash
npm install
npm run dist
```

Çıktılar `release/` klasöründe:

| Dosya | Açıklama |
|-------|----------|
| `SharkProxy-1.0.0-win-x64.exe` | **Kurulum (setup)** — NSIS, klasör seçilebilir, Start Menu + masaüstü kısayolu |
| `SharkProxy-1.0.0-portable.exe` | **Portable** — kurulumsuz, tek dosya, çift tıkla çalışır |

İkon her ikisinde `shark.ico`. Packaged build'de `client/` kaynakları
`%APPDATA%\SharkProxy\client-src` klasörüne açılır (asar salt okunur olduğundan
gcc oraya yazamaz), Builder sekmesi oradan derler.