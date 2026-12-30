(() => {
  "use strict";

  const GAME_NAME = "Euro Truck Simulator 2";
  const CLIENT_VERSION = { class: "Version", major: 0, minor: 6, build: 8 };
  const GOAL_LOCATION_PREFIX = "Delivery City Goal: ";
  const CITY_DISCOVERY_PREFIX = "City Discovered: ";
  const DELIVERY_CITY_PREFIX = "Delivery City: ";
  const MAP_STYLE_URL = "https://tiles.openfreemap.org/styles/dark";

  const state = {
    socket: null,
    roomInfo: null,
    locationIds: {},
    goalCities: new Set(),
    checkedLocations: new Set(),
    connected: false,
    connecting: false,
    manualClose: false,
    slotName: "",
    map: null,
    mapBounds: null,
    mapHasBeenFitted: false,
    mapHasUserInteracted: false,
    mapResizeObserver: null,
    mapResizeFrame: 0,
    activeCityPopup: null
  };

  const el = {
    form: document.getElementById("connection-form"),
    server: document.getElementById("server-address"),
    slot: document.getElementById("slot-name"),
    password: document.getElementById("room-password"),
    connectButton: document.getElementById("connect-button"),
    headerStatus: document.getElementById("header-status"),
    connectionMessage: document.getElementById("connection-message"),
    sessionLabel: document.getElementById("session-label"),
    progressCount: document.getElementById("progress-count"),
    progressTotal: document.getElementById("progress-total"),
    progressCaption: document.getElementById("progress-caption"),
    progressPercent: document.getElementById("progress-percent"),
    progressFill: document.getElementById("progress-fill"),
    progressBar: document.getElementById("progress-bar"),
    cityGroups: document.getElementById("city-groups"),
    citySearch: document.getElementById("city-search"),
    citySummary: document.getElementById("city-summary"),
    map: document.getElementById("europe-map")
  };

  function send(packet) {
    if (!state.socket || state.socket.readyState !== WebSocket.OPEN) return;
    state.socket.send(JSON.stringify([packet]));
  }

  function makeSocketAddress(value) {
    let address = value.trim().replace(/\/+$/, "");
    if (!address) throw new Error("Enter the server address.");

    if (/^https:\/\//i.test(address)) {
      address = address.replace(/^https:/i, "wss:");
    } else if (/^http:\/\//i.test(address)) {
      address = address.replace(/^http:/i, "ws:");
    } else if (!/^wss?:\/\//i.test(address)) {
      const protocol = window.location.protocol === "https:" ? "wss://" : "ws://";
      address = protocol + address;
    }

    const parsed = new URL(address);
    if (parsed.protocol !== "ws:" && parsed.protocol !== "wss:") {
      throw new Error("The address must use ws:// or wss://.");
    }
    return parsed.toString();
  }

  function makeUuid() {
    if (window.crypto && typeof window.crypto.randomUUID === "function") {
      return window.crypto.randomUUID();
    }

    return "xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx".replace(/[xy]/g, (char) => {
      const random = Math.random() * 16 | 0;
      return (char === "x" ? random : (random & 0x3 | 0x8)).toString(16);
    });
  }

  function setMessage(message, type = "") {
    if (!el.connectionMessage) {
      console.info("[ETS2 Tracker]", message);
      return;
    }

    el.connectionMessage.textContent = message;
    el.connectionMessage.className = "connection-message" + (type ? ` is-${type}` : "");
  }

  function setConnectionState(label, online = false) {
    if (!el.headerStatus) return;

    el.headerStatus.classList.toggle("is-online", online);
    const statusText = el.headerStatus.querySelector("span");
    if (statusText) statusText.textContent = label;
  }

  function setBusy(busy) {
    state.connecting = busy;
    if (!el.connectButton) return;

    el.connectButton.disabled = busy;
    const buttonText = el.connectButton.querySelector("span");
    if (buttonText) buttonText.textContent = busy ? "Connecting…" : "Connect";
  }

  function clearGoal() {
    state.goalCities.clear();
    state.checkedLocations.clear();
    state.locationIds = {};

    if (el.sessionLabel) el.sessionLabel.textContent = "";
    updateProgress();
    renderCities();
  }

  function disconnect(showMessage = true) {
    state.manualClose = true;

    if (state.socket && state.socket.readyState < WebSocket.CLOSING) {
      state.socket.close(1000, "Tracker disconnected");
    }

    state.socket = null;
    state.connected = false;
    setBusy(false);
    setConnectionState("OFFLINE", false);

    const buttonText = el.connectButton && el.connectButton.querySelector("span");
    if (buttonText) buttonText.textContent = "Connect";

    if (showMessage) setMessage("Disconnected from the room.");
    clearGoal();
  }

  function handleRoomInfo(packet) {
    state.roomInfo = packet;
    setMessage("Server found. Retrieving game data…");
    send({ cmd: "GetDataPackage", games: [GAME_NAME] });
  }

  function handleDataPackage(packet) {
    const games = packet.data && packet.data.games ? packet.data.games : {};
    const gameData = games[GAME_NAME];

    if (!gameData || !gameData.location_name_to_id) {
      setMessage("The DataPackage does not contain Euro Truck Simulator 2 data.", "error");
      disconnect(false);
      return;
    }

    state.locationIds = gameData.location_name_to_id;

    const requiredLocationsExist = window.ETS2_CITIES.every(({ cities }) =>
      cities.every((city) => Number.isSafeInteger(Number(state.locationIds[GOAL_LOCATION_PREFIX + city])))
    );

    if (!requiredLocationsExist) {
      setMessage("The ETS2 DataPackage is missing one or more goal checks. Make sure the APWorld is up to date.", "error");
      disconnect(false);
      return;
    }

    send({
      cmd: "Connect",
      password: el.password ? el.password.value || null : null,
      game: GAME_NAME,
      name: state.slotName,
      uuid: makeUuid(),
      version: CLIENT_VERSION,
      items_handling: 0,
      tags: ["Tracker"],
      slot_data: true
    });

    setMessage("Game data received. Authenticating the slot…");
  }

  function handleConnected(packet) {
    const slotData = packet.slot_data || {};
    const selectedCities = slotData.delivery_cities_goal_cities;

    if (!Array.isArray(selectedCities) || selectedCities.length === 0) {
      setMessage("This slot does not provide a list of goal cities. Make sure the ETS2 APWorld is up to date.", "error");
      disconnect(false);
      return;
    }

    state.goalCities = new Set(selectedCities);
    state.checkedLocations = new Set((packet.checked_locations || []).map(Number));
    state.connected = true;

    setBusy(false);
    setConnectionState("CONNECTED", true);

    const slotInfo = packet.slot_info && packet.slot_info[String(packet.slot)];
    const playerName = slotInfo && slotInfo.name ? slotInfo.name : state.slotName;
    const seedName = state.roomInfo && state.roomInfo.seed_name ? state.roomInfo.seed_name : "Archipelago room";

    if (el.sessionLabel) el.sessionLabel.textContent = `${playerName} / ${seedName}`;
    setMessage("Connected. Progress is updating in real time.", "success");

    const buttonText = el.connectButton && el.connectButton.querySelector("span");
    if (buttonText) buttonText.textContent = "Disconnect";

    updateProgress();
    renderCities();
  }

  function handlePacket(packet) {
    switch (packet.cmd) {
      case "RoomInfo":
        if (!state.locationIds || Object.keys(state.locationIds).length === 0) {
          handleRoomInfo(packet);
        }
        break;

      case "DataPackage":
        handleDataPackage(packet);
        break;

      case "Connected":
        handleConnected(packet);
        break;

      case "RoomUpdate":
        if (Array.isArray(packet.checked_locations)) {
          packet.checked_locations.forEach((locationId) => state.checkedLocations.add(Number(locationId)));
          updateProgress();
          renderCities();
        }
        break;

      case "ConnectionRefused": {
        const errors = Array.isArray(packet.errors) ? packet.errors : [];
        const messages = {
          InvalidSlot: "Slot name not found.",
          InvalidGame: "This slot does not belong to Euro Truck Simulator 2.",
          InvalidPassword: "Incorrect or missing password.",
          IncompatibleVersion: "Incompatible Archipelago protocol version.",
          InvalidItemsHandling: "The server rejected the connection settings."
        };

        setMessage(errors.map((error) => messages[error] || error).join(" ") || "The server refused the connection.", "error");
        setBusy(false);
        setConnectionState("REJECTED", false);
        state.manualClose = true;

        if (state.socket) state.socket.close(1000, "Connection refused");
        state.socket = null;
        break;
      }

      case "InvalidPacket":
        setMessage(packet.text || "The server reported an invalid packet.", "error");
        break;

      default:
        break;
    }
  }

  function connect() {
    if (state.socket && state.socket.readyState < WebSocket.CLOSING) {
      disconnect();
      return;
    }

    let address;
    try {
      address = makeSocketAddress(el.server ? el.server.value : "");
    } catch (error) {
      setMessage(error.message, "error");
      return;
    }

    state.manualClose = false;
    state.slotName = el.slot ? el.slot.value.trim() : "";

    if (!state.slotName) {
      setMessage("Enter your exact slot name.", "error");
      return;
    }

    clearGoal();
    setBusy(true);
    setConnectionState("CONNECTING…", false);
    setMessage("Opening WebSocket connection…");

    try {
      state.socket = new WebSocket(address);
    } catch (error) {
      setBusy(false);
      setMessage("Invalid WebSocket address: " + error.message, "error");
      return;
    }

    state.socket.addEventListener("open", () => {
      setMessage("Connection opened. Waiting for room information…");
    });

    state.socket.addEventListener("message", (event) => {
      let packets;
      try {
        packets = JSON.parse(event.data);
      } catch (error) {
        setMessage("Received an unreadable response from the server.", "error");
        return;
      }

      (Array.isArray(packets) ? packets : [packets]).forEach(handlePacket);
    });

    state.socket.addEventListener("error", () => {
      setMessage("Connection failed. Check the address and make sure the server supports the WS/WSS protocol used by this page.", "error");
    });

    state.socket.addEventListener("close", (event) => {
      const wasManual = state.manualClose;
      state.socket = null;
      state.connected = false;
      setBusy(false);
      setConnectionState("OFFLINE", false);

      const buttonText = el.connectButton && el.connectButton.querySelector("span");
      if (buttonText) buttonText.textContent = "Connect";

      if (!wasManual && !event.wasClean) {
        setMessage("The connection to the server was interrupted. You can try again.", "error");
      }

      if (!wasManual) clearGoal();
      state.manualClose = false;
    });
  }

  function getLocationId(locationName) {
    const rawId = state.locationIds[locationName];
    if (rawId === undefined || rawId === null) return null;

    const id = Number(rawId);
    return Number.isSafeInteger(id) ? id : null;
  }

  function cityLocationId(city) {
    return getLocationId(GOAL_LOCATION_PREFIX + city);
  }

  function isCityVisited(city) {
    const visitCheckNames = [
      CITY_DISCOVERY_PREFIX + city,
      DELIVERY_CITY_PREFIX + city
    ];

    return visitCheckNames.some((locationName) => {
      const locationId = getLocationId(locationName);
      return locationId !== null && state.checkedLocations.has(locationId);
    });
  }

  function cityStatus(city) {
    const isTarget = state.goalCities.has(city);
    const goalLocationId = cityLocationId(city);
    const isComplete = isTarget && goalLocationId !== null && state.checkedLocations.has(goalLocationId);

    if (isComplete) return "complete";
    if (isTarget) return "pending";
    if (isCityVisited(city)) return "visited";

    return "outside";
  }

  function getProgress() {
    let completed = 0;

    state.goalCities.forEach((city) => {
      const locationId = cityLocationId(city);
      if (locationId !== null && state.checkedLocations.has(locationId)) completed += 1;
    });

    return { completed, total: state.goalCities.size };
  }

  function updateProgress() {
    const { completed, total } = getProgress();
    const percent = total > 0 ? Math.round((completed / total) * 100) : 0;

    if (el.progressCount) el.progressCount.textContent = state.goalCities.size ? String(completed) : "—";
    if (el.progressTotal) el.progressTotal.textContent = state.goalCities.size ? `/ ${total}` : "/ —";
    if (el.progressPercent) el.progressPercent.textContent = state.goalCities.size ? `${percent}%` : "—%";
    if (el.progressFill) el.progressFill.style.width = `${percent}%`;
    if (el.progressBar) el.progressBar.setAttribute("aria-valuenow", String(percent));

    if (!el.progressCaption) return;

    if (!total) {
      el.progressCaption.textContent = "Waiting for connection.";
    } else if (completed === total) {
      el.progressCaption.textContent = "Goal completed.";
    } else {
      const remaining = total - completed;
      el.progressCaption.textContent = `${remaining} cit${remaining === 1 ? "y" : "ies"} remaining.`;
    }
  }

  function createCountryBlock(country, cities, query) {
    const matchingCities = cities.filter((city) => city.toLocaleLowerCase("en").includes(query));
    if (matchingCities.length === 0) return null;

    const block = document.createElement("section");
    block.className = "country-block";

    const heading = document.createElement("div");
    heading.className = "country-heading";

    const title = document.createElement("h3");
    title.textContent = country;

    const count = document.createElement("span");
    count.className = "country-count";
    count.textContent = `${matchingCities.length} ${matchingCities.length === 1 ? "CITY" : "CITIES"}`;

    heading.append(title, count);

    const list = document.createElement("div");
    list.className = "city-list";

    matchingCities.forEach((city) => {
      const name = document.createElement("span");
      name.className = "city-name";
      name.textContent = city;

      const status = cityStatus(city);
      name.classList.add(
        status === "complete" ? "is-complete" :
        status === "pending" ? "is-pending" :
        status === "visited" ? "is-visited" :
        "is-outside"
      );

      name.title = status === "complete"
        ? "Goal delivery completed"
        : status === "pending"
          ? "Required city - delivery still needed"
          : status === "visited"
            ? "City visited"
            : "Not visited and not part of this seed's goal";

      list.appendChild(name);
    });

    block.append(heading, list);
    return block;
  }

  function renderCities() {
    if (!el.cityGroups || !Array.isArray(window.ETS2_CITIES)) return;

    const query = el.citySearch
      ? el.citySearch.value.trim().toLocaleLowerCase("en")
      : "";

    el.cityGroups.replaceChildren();

    let visibleGroups = 0;

    window.ETS2_CITIES.forEach(({ country, cities }) => {
      const block = createCountryBlock(country, cities, query);
      if (block) {
        visibleGroups += 1;
        el.cityGroups.appendChild(block);
      }
    });

    if (visibleGroups === 0) {
      const noResults = document.createElement("div");
      noResults.className = "no-results";
      noResults.textContent = "No cities match your search.";
      el.cityGroups.appendChild(noResults);
    }

    renderMap();
  }

  // city-coordinates.js generated by geocode.js stores [latitude, longitude].
  // GeoJSON / MapLibre requires [longitude, latitude].
  function toMapCoordinates(rawCoordinates) {
    if (!Array.isArray(rawCoordinates) || rawCoordinates.length < 2) return null;

    const latitude = Number(rawCoordinates[0]);
    const longitude = Number(rawCoordinates[1]);

    if (!Number.isFinite(latitude) || !Number.isFinite(longitude)) return null;
    if (latitude < -90 || latitude > 90 || longitude < -180 || longitude > 180) return null;

    return [longitude, latitude];
  }

  function getCityFeatureCollection() {
    const features = [];
    const missingCoordinates = [];

    window.ETS2_CITIES.forEach(({ cities }) => {
      cities.forEach((city) => {
        const rawCoordinates = window.ETS2_CITY_COORDS && window.ETS2_CITY_COORDS[city];
        const mapCoordinates = toMapCoordinates(rawCoordinates);

        if (!mapCoordinates) {
          missingCoordinates.push(city);
          return;
        }

        const status = cityStatus(city);
        features.push({
          type: "Feature",
          id: city,
          geometry: {
            type: "Point",
            coordinates: mapCoordinates
          },
          properties: {
            city,
            goal: state.goalCities.has(city),
            status,
            complete: state.connected && status === "complete"
          }
        });
      });
    });

    if (missingCoordinates.length) {
      console.warn(
        "ETS2 Tracker: coordinates are missing for the following cities:",
        missingCoordinates
      );
    }

    return { type: "FeatureCollection", features };
  }

  function fitMapToCities() {
    if (!state.map || !state.mapBounds || state.mapBounds.isEmpty() || !state.map.isStyleLoaded()) return false;

    const rect = el.map.getBoundingClientRect();
    if (rect.width < 2 || rect.height < 2) return false;

    state.map.resize();
    const padding = Math.max(24, Math.min(64, Math.round(Math.min(rect.width, rect.height) * 0.06)));

    state.map.fitBounds(state.mapBounds, {
      padding: {
        top: padding,
        right: padding,
        bottom: padding,
        left: padding
      },
      maxZoom: 5.4,
      duration: 0
    });

    state.mapHasBeenFitted = true;
    return true;
  }

  function scheduleMapResize() {
    if (!state.map) return;

    if (state.mapResizeFrame) {
      cancelAnimationFrame(state.mapResizeFrame);
    }

    state.mapResizeFrame = requestAnimationFrame(() => {
      state.mapResizeFrame = 0;
      if (!state.map) return;

      state.map.resize();

      // Refit while the user has not manually moved or zoomed the map.
      // This keeps the complete city area framed after a layout/aspect-ratio change.
      if (!state.mapHasUserInteracted && state.mapBounds) {
        fitMapToCities();
      }
    });
  }

  function observeMapSize() {
    if (!el.map) return;

    if (typeof ResizeObserver !== "undefined") {
      state.mapResizeObserver = new ResizeObserver(scheduleMapResize);
      state.mapResizeObserver.observe(el.map);
    }

    window.addEventListener("resize", scheduleMapResize);
    window.addEventListener("orientationchange", scheduleMapResize);
  }

  function initMap() {
    if (!window.maplibregl || !el.map) {
      setMessage("The map could not be loaded. Check your internet connection.", "error");
      return;
    }

    state.map = new maplibregl.Map({
      container: el.map,
      style: MAP_STYLE_URL,
      center: [8.5, 50.5],
      projection: { type: "mercator" },
      zoom: 4.2,
      minZoom: 3,
      maxZoom: 17,
      attributionControl: false,
      pitchWithRotate: false,
      dragRotate: false
    });

    state.map.addControl(new maplibregl.NavigationControl({ showCompass: false }), "top-right");
    state.map.addControl(new maplibregl.AttributionControl({
      compact: true,
      customAttribution: '&copy; <a href="https://openfreemap.org/">OpenFreeMap</a> &copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a> contributors'
    }), "bottom-right");

    state.map.on("load", () => {
      const hiddenBaseLayers = [
        "place_other",
        "place_suburb",
        "place_village",
        "place_town",
        "place_city",
        "place_city_large",
        "place_state",
        "highway_name_other",
        "highway_name_motorway",
        "road_area_pier",
        "road_pier",
        "highway_path",
        "highway_minor",
        "highway_major_casing",
        "highway_major_inner",
        "highway_major_subtle",
        "highway_motorway_casing",
        "highway_motorway_inner",
        "highway_motorway_subtle",
        "road_oneway",
        "road_oneway_opposite",
        "railway_transit",
        "railway_transit_dashline",
        "railway_minor",
        "railway_minor_dashline",
        "railway",
        "railway_dashline"
      ];

      hiddenBaseLayers.forEach((layerId) => {
        if (state.map.getLayer(layerId)) {
          state.map.setLayoutProperty(layerId, "visibility", "none");
        }
      });

      const cityData = getCityFeatureCollection();
      state.map.addSource("ets2-cities", {
        type: "geojson",
        data: cityData
      });

      state.map.addLayer({
        id: "ets2-city-glow",
        type: "circle",
        source: "ets2-cities",
        filter: ["==", ["get", "complete"], true],
        paint: {
          "circle-radius": ["interpolate", ["linear"], ["zoom"], 3, 5, 8, 8, 13, 11],
          "circle-color": "#26ff00",
          "circle-opacity": 0.23,
          "circle-blur": 0.8
        }
      });

      state.map.addLayer({
        id: "ets2-city-points",
        type: "circle",
        source: "ets2-cities",
        layout: {
          "circle-sort-key": [
            "case",
            ["==", ["get", "complete"], true],
            3,
            ["==", ["get", "goal"], true],
            2,
            ["==", ["get", "status"], "visited"],
            1,
            0
          ]
        },
        paint: {
          "circle-radius": [
            "case",
            ["==", ["get", "complete"], true],
            8,
            ["==", ["get", "goal"], true],
            7,
            5
          ],
          "circle-color": [
            "case",
            ["==", ["get", "complete"], true],
            "#26ff00",
            ["==", ["get", "goal"], true],
            "#fac24b",
            ["==", ["get", "status"], "visited"],
            "#ffffff",
            "#6b6b6b"
          ],
          "circle-stroke-color": [
            "case",
            ["==", ["get", "complete"], true],
            "#1dc000",
            ["==", ["get", "goal"], true],
            "#806021",
            ["==", ["get", "status"], "visited"],
            "#d9dedb",
            "#414a43"
          ],
          "circle-stroke-width": 1.5
        }
      });

      state.map.addLayer({
        id: "ets2-city-labels",
        type: "symbol",
        source: "ets2-cities",
        filter: ["==", ["get", "goal"], true],
        layout: {
          "text-field": ["get", "city"],
          "text-font": ["Noto Sans Regular"],
          "text-size": [
            "interpolate",
            ["linear"],
            ["zoom"],
            3, 9,
            5, 11,
            8, 13
          ],
          "text-anchor": "top",
          "text-offset": [0, 0.9],
          "text-allow-overlap": true,
          "text-ignore-placement": true
        },
        paint: {
          "text-color": "#ffffff",
          "text-halo-color": "#15191b",
          "text-halo-width": 1.5
        }
      });

      state.mapBounds = new maplibregl.LngLatBounds();
      cityData.features.forEach((feature) => state.mapBounds.extend(feature.geometry.coordinates));
      fitMapToCities();

      // Only treat real user gestures as manual map navigation.
      const markMapAsUserControlled = (event) => {
        if (event && event.originalEvent) state.mapHasUserInteracted = true;
      };
      state.map.on("movestart", markMapAsUserControlled);
      state.map.on("zoomstart", markMapAsUserControlled);
      state.map.on("dragstart", () => { state.mapHasUserInteracted = true; });

      state.map.on("click", "ets2-city-points", (event) => {
        const feature = event.features && event.features[0];
        if (!feature) return;

        const city = feature.properties.city;
        if (!city) return;

        if (state.activeCityPopup) state.activeCityPopup.remove();

        state.activeCityPopup = new maplibregl.Popup({
          offset: 10,
          closeButton: false,
          closeOnClick: true
        })
          .setLngLat(event.lngLat)
          .setDOMContent(makeCityPopup(city))
          .addTo(state.map);
      });

      state.map.on("mouseenter", "ets2-city-points", () => {
        state.map.getCanvas().style.cursor = "pointer";
      });

      state.map.on("mouseleave", "ets2-city-points", () => {
        state.map.getCanvas().style.cursor = "";
      });

      renderMap();
    });

    state.map.on("error", (event) => {
      if (event && event.error) {
        console.warn("MapLibre:", event.error.message || event.error);
      }
    });

    observeMapSize();
  }

  function makeCityPopup(city) {
    const content = document.createElement("div");
    content.className = "map-popup";

    const name = document.createElement("strong");
    name.textContent = city;
    content.appendChild(name);

    const status = document.createElement("span");
    status.className = "map-popup-status";

    const cityState = cityStatus(city);
    const complete = state.connected && cityState === "complete";
    status.textContent = complete
      ? "Goal delivery completed"
      : cityState === "pending"
        ? "Required city - delivery still needed"
        : cityState === "visited"
          ? "City visited"
          : "Not visited and not part of the goal";

    if (complete) status.classList.add("is-complete");
    if (cityState === "pending") status.classList.add("is-pending");
    if (cityState === "visited") status.classList.add("is-visited");
    if (cityState === "outside") status.classList.add("is-outside");
    content.appendChild(status);
    return content;
  }

  function renderMap() {
    if (!state.map || !state.map.isStyleLoaded() || !state.map.getSource("ets2-cities")) return;

    state.map.getSource("ets2-cities").setData(getCityFeatureCollection());

    if (state.activeCityPopup && state.activeCityPopup.isOpen()) {
      const popupCity = state.activeCityPopup.getElement()?.querySelector(".map-popup strong")?.textContent;
      if (popupCity) {
        state.activeCityPopup.setDOMContent(makeCityPopup(popupCity));
      }
    }
  }

  if (el.form) {
    el.form.addEventListener("submit", (event) => {
      event.preventDefault();
      connect();
    });
  }

  if (el.citySearch) {
    el.citySearch.addEventListener("input", renderCities);
  }

  initMap();
  renderCities();
  updateProgress();
})();
