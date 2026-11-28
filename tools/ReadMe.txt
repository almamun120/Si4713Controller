How to test the HTTP server from a browser (and curl/Postman)
1.	Start the application and click Start Server in the UI.
2.	Browser (GET):
•	Open your browser and visit:
•	http://localhost:8000/set?station=MyStation&radio=Hello
•	http://localhost:8000/station?station=MyStation
•	http://localhost:8000/radio?radio=Hello
•	The page should show "OK" and the app's RDS fields should update.
3.	curl (GET):
•	curl "http://localhost:8000/set?station=MyStation&radio=Hello"
4.	curl (POST JSON):
•	curl -X POST -H "Content-Type: application/json" -d "{"station":"MyStation","radio":"Hello"}" http://localhost:8000/
•	or: curl -X POST -H "Content-Type: application/json" -d "{"station":"MyStation"}" http://localhost:8000/
5.	Postman / REST client:
•	POST JSON to http://localhost:8000/ with body { "station":"My", "radio":"Hi" }.


For Start Youtube Title Capture
•       python rds.py --serial-port COM6 --cycle-interval 15