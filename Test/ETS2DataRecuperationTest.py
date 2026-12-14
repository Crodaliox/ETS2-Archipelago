from ets2la_telemetry import TelemetryReader
import time

reader = TelemetryReader()

print("Diagnostic ETS2 Telemetry")

while True:
    connected = reader.connected()

    if not connected:
        print("❌ Plugin ETS2 non détecté")
        time.sleep(1)
        continue

    telemetry = reader.get_telemetry(timeout_ms=1000)

    if telemetry is None:
        print("⚠️ Plugin connecté, mais aucune donnée reçue")
        continue

    if not telemetry.valid:
        print("⚠️ Données invalides")
        continue

    truck = telemetry.truck

    print(
        f"Speed {truck.speed * 3.6:6.1f} km/h | "
        f"RPM {truck.engine_rpm:5.0f} | "
        f"Age {telemetry.age_ms():.2f} ms"
    )