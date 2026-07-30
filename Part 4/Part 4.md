
<div dir="rtl" style="font-size:3rem;">
لیست کتابخانه‌های مورد نیاز برای اجرا و تست این بخش: 
</div>

<ul style="font-size:3rem;">
    <li>docker</li>
    <li>curl</li>
</ul>

<div dir="rtl" style="font-size:3rem;">
<b>توجه</b>: در اجرای دستورات زیر بسته به تنظیمات سیستم شما، ممکن است نیاز باشد در اول دستور کلمه sudo را اضافه کنید.
</div>

<div dir="rtl" style="font-size:3rem;">
ساختن سرویس‌های داکر:
</div>
  
```
docker compose build --build-arg CACHEBUST=1
```

<div dir="rtl" style="font-size:3rem;">
اجرای سرویس‌ها داکر:
</div>
  
```
docker compose compose up -d
```

<div dir="rtl" style="font-size:3rem;">
بررسی وضعیت سرویس‌های داکر:
</div>
  
```
docker compose ps -a
```

<div dir="rtl" style="font-size:3rem;">
نحوه دسترسی به کامند لاین کانتینر‌ها:
</div>

```
docker exec -it {container_name} bash
```

<div dir="rtl" style="font-size:3rem;">
نحوه خواند لاگ‌های کانتینر‌ها:
</div>

```
docker logs {container_name}
```

<div dir="rtl" style="font-size:3rem;">
گرفتن اخرین داده ثبت شده توسط یک سنسور:
</div>
  
```
curl "http://localhost:{MASTER_IP}?sensor_id={SENSOR_ID}&field_type=0" # Name
curl "http://localhost:{MASTER_IP}?sensor_id={SENSOR_ID}&field_type=1" # Location
curl "http://localhost:{MASTER_IP}?sensor_id={SENSOR_ID}&field_type=2" # Last Value
```
<div dir="rtl" style="font-size:3rem;">
مقدار MASTER_IP در فایل env. برابر 8001 قرار داده شده است.
در دستور curl نیز MASTER_IP را برابر همین مقدار قرار دهید.
</div>

<div dir="rtl" style="font-size:3rem;">
برای تست کامل این بخش، پس راه‌اندازی سرویس‌های داکر، برنامه part4_test.sh را اجرا کنید.
</div>

<div dir="rtl" style="font-size:3rem;">
    <b>توجه</b>: بسته به سیستم شما، هنگام اجرای اسکریپت تست، به دلیل ناآشنا بودن اسکریپت، ممکن است اجرای آن با ارور permission denied روبرو شود. در این صورت می‌توانید مالکیت اسکریپت را تغییر دهید.
</div>

```
chmod +x part4_test.sh
```

<div dir="rtl" style="font-size:3rem;">
و یا اینکه آن را با ابزار bash اجرا کنید.
</div>

```
bash part4_test.sh
```