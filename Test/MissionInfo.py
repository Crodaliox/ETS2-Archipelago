from ets2la_telemetry import TelemetryReader
import time


def decode(value):
    """Convertit les chaînes bytes en texte."""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace").rstrip("\x00")
    return str(value)


def main():
    reader = TelemetryReader()

    last_delivery_count = None
    last_job = None
    was_connected = False

    print("ETS2 Archipelago Client")
    print("En attente d'ETS2...")

    try:
        while True:

            # Vérification de la connexion
            if not reader.connected():
                if was_connected:
                    print("\nConnexion ETS2 perdue.")

                was_connected = False
                last_delivery_count = None
                last_job = None

                time.sleep(1)
                continue

            if not was_connected:
                print("\nConnexion ETS2 établie !")
                was_connected = True

            telemetry = reader.get_telemetry(timeout_ms=1000)

            if telemetry is None or not telemetry.valid:
                continue

            truck = telemetry.truck
            job = telemetry.job
            events = telemetry.events

            # Mémoriser la mission actuelle
            if job.present:
                last_job = {
                    "cargo_id": decode(job.cargo_id),
                    "cargo": decode(job.cargo),
                    "source": decode(job.source_city),
                    "destination": decode(job.destination_city),
                    "market": decode(job.market),
                }

            # Affichage du camion
            cargo = last_job["cargo"] if last_job else "Aucune mission"

            print(
                f"\rSpeed {truck.speed * 3.6:6.1f} km/h | "
                f"RPM {truck.engine_rpm:5.0f} | "
                f"Mission {cargo[:25]:25}",
                end="",
                flush=True
            )

            # Détection d'une nouvelle livraison
            delivery = events.job_delivered

            if last_delivery_count is None:
                last_delivery_count = delivery.count

            elif delivery.count != last_delivery_count:

                print("\n\n====== LIVRAISON DETECTEE ======")

                if last_job:
                    print("Marchandise :", last_job["cargo"])
                    print("Identifiant :", last_job["cargo_id"])
                    print("Départ :", last_job["source"])
                    print("Destination :", last_job["destination"])

                print("Revenu :", delivery.revenue, "€")
                print("XP :", delivery.earned_xp)
                print("Dégâts :", f"{delivery.cargo_damage * 100:.1f}%")
                print("Distance :", delivery.distance_km, "km")

                print("================================\n")

                last_delivery_count = delivery.count
                last_job = None

    except KeyboardInterrupt:
        print("\nArrêt du client.")


if __name__ == "__main__":
    main()