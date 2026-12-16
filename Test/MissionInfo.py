
from ets2la_telemetry import TelemetryReader

import json
import time

from pathlib import Path
from datetime import datetime


# Configuration
DATA_DIR = Path(__file__).parent / "data"
HISTORY_FILE = DATA_DIR / "deliveries.json"


DISPLAY_INTERVAL = 1.0
RECONNECT_INTERVAL = 2.0


def decode(value):
    """Convertit les chaînes bytes en texte."""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace").rstrip("\x00")

    return str(value)


def load_history():
    """Charge l'historique des livraisons."""

    DATA_DIR.mkdir(parents=True, exist_ok=True)

    if not HISTORY_FILE.exists():
        return {
            "total_deliveries": 0,
            "last_telemetry_delivery_count": None,
            "deliveries": []
        }

    try:
        with HISTORY_FILE.open("r", encoding="utf-8") as file:
            history = json.load(file)

        if not isinstance(history, dict):
            raise ValueError("Format d'historique invalide")

        if not isinstance(history.get("deliveries"), list):
            raise ValueError("Liste des livraisons invalide")

        # Migration des anciens fichiers JSON
        history.setdefault(
            "total_deliveries",
            sum(
                item.get("events_since_last_poll", 1)
                for item in history["deliveries"]
            )
        )

        history.setdefault(
            "last_telemetry_delivery_count",
            None
        )

        if not isinstance(history["total_deliveries"], int):
            raise ValueError("Compteur total invalide")

        return history

    except (json.JSONDecodeError, ValueError) as error:
        raise RuntimeError(
            f"Impossible de lire {HISTORY_FILE} : {error}"
        )


def save_history(history):
    """Enregistre l'historique de manière atomique."""

    DATA_DIR.mkdir(parents=True, exist_ok=True)

    temp_file = HISTORY_FILE.with_suffix(".tmp")

    with temp_file.open("w", encoding="utf-8") as file:
        json.dump(history, file, indent=4, ensure_ascii=False)

    temp_file.replace(HISTORY_FILE)


def main():

    history = load_history()

    # Compteur persistant
    last_delivery_count = history["last_telemetry_delivery_count"]

    # Gestion de la connexion
    reader = None
    last_job = None
    was_connected = False

    # Timers
    last_display_time = 0.0
    last_wait_message = 0.0

    print("ETS2 Archipelago Client")
    print(f"Livraisons enregistrées : {history['total_deliveries']}")
    print("En attente d'ETS2...")

    try:
        while True:

            # ==========================================
            # CONNEXION AUTOMATIQUE
            # ==========================================

            if reader is None:

                candidate = TelemetryReader()

                if candidate.connected():

                    reader = candidate
                    was_connected = True

                    print("\nConnexion ETS2 établie !")

                    last_job = None
                    last_display_time = 0.0

                else:

                    del candidate

                    now = time.monotonic()

                    if now - last_wait_message >= 5.0:
                        print(
                            "\rEn attente d'ETS2...",
                            end="",
                            flush=True
                        )

                        last_wait_message = now

                    time.sleep(RECONNECT_INTERVAL)
                    continue

            # ==========================================
            # VERIFICATION DE LA CONNEXION
            # ==========================================

            if not reader.connected():

                print("\nConnexion ETS2 perdue.")

                reader = None
                last_job = None

                # On conserve last_delivery_count
                continue

            # ==========================================
            # LECTURE TELEMETRIE
            # ==========================================

            telemetry = reader.get_telemetry(timeout_ms=1000)

            if telemetry is None:

                if not reader.connected():
                    print("\nConnexion ETS2 perdue.")
                    reader = None
                    last_job = None

                continue

            if not telemetry.valid:
                continue

            truck = telemetry.truck
            job = telemetry.job
            events = telemetry.events



            # ==========================================
            # MEMORISATION DE LA MISSION
            # ==========================================

            if job.present:

                last_job = {
                    "cargo_id": decode(job.cargo_id),
                    "cargo": decode(job.cargo),
                    "source": decode(job.source_city),
                    "destination": decode(job.destination_city),
                    "market": decode(job.market)
                }

            # ==========================================
            # DETECTION DES LIVRAISONS
            # ==========================================

            delivery = events.job_delivered
            current_count = delivery.count

            if last_delivery_count is None:

                # Première initialisation du compteur
                last_delivery_count = current_count

                history["last_telemetry_delivery_count"] = current_count

            elif current_count < last_delivery_count:

                # Réinitialisation du compteur ETS2
                print("\nRéinitialisation du compteur ETS2 détectée.")

                last_delivery_count = current_count
                history["last_telemetry_delivery_count"] = current_count

            elif current_count > last_delivery_count:

                # Nombre de nouvelles livraisons
                new_deliveries = current_count - last_delivery_count

                previous_total = history["total_deliveries"]

                # Mise à jour des compteurs
                history["total_deliveries"] += new_deliveries
                history["last_telemetry_delivery_count"] = current_count

                # Création de l'enregistrement
                record = {
                    "delivery_number_start": previous_total + 1,
                    "delivery_number_end": history["total_deliveries"],
                    "events_since_last_poll": new_deliveries,

                    "detected_at": datetime.now().astimezone().isoformat(
                        timespec="seconds"
                    ),

                    "event_count": current_count,

                    "cargo_id": last_job["cargo_id"] if last_job else None,
                    "cargo": last_job["cargo"] if last_job else None,
                    "source": last_job["source"] if last_job else None,
                    "destination": last_job["destination"] if last_job else None,
                    "market": last_job["market"] if last_job else None,

                    "revenue": delivery.revenue,
                    "xp": delivery.earned_xp,
                    "cargo_damage_percent": delivery.cargo_damage * 100,
                    "distance_km": delivery.distance_km
                }

                # Ajout à l'historique
                history["deliveries"].append(record)

                # Enregistrement JSON
                save_history(history)

                # Affichage
                print("\n\n====== LIVRAISON DETECTEE ======")

                print("Marchandise :", record["cargo"])
                print("Identifiant :", record["cargo_id"])
                print("Départ :", record["source"])
                print("Destination :", record["destination"])

                print("Revenu :", record["revenue"], "€")
                print("XP :", record["xp"])
                print("Dégâts :", f"{record['cargo_damage_percent']:.1f}%")
                print("Distance :", record["distance_km"], "km")

                print("Nouvelles livraisons :", new_deliveries)
                print("Total des livraisons :", history["total_deliveries"])


                if new_deliveries > 1:
                    print(
                        "Attention : les détails correspondent au dernier "
                        "événement observé, pas individuellement à chaque livraison."
                    )

                print("Enregistré dans :", HISTORY_FILE)
                print("================================\n")

                last_job = None

                last_delivery_count = current_count

            # ==========================================
            # AFFICHAGE DU CAMION
            # ==========================================

            now = time.monotonic()

            if now - last_display_time >= DISPLAY_INTERVAL:

                cargo = last_job["cargo"] if last_job else "Aucune mission"

                print(
                    f"\rSpeed {truck.speed * 3.6:6.1f} km/h | "
                    f"RPM {truck.engine_rpm:5.0f} | "
                    f"Total livraisons {history['total_deliveries']:5} | "
                    f"Mission {cargo[:25]:25}",
                    end="",
                    flush=True
                )

                last_display_time = now

    except KeyboardInterrupt:
        print("\nArrêt du client ETS2.")


if __name__ == "__main__":
    main()
