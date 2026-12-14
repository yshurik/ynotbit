// Swagger UI for the local REST API. ynotbit serves this page at /docs/ under a strict
// Content-Security-Policy: no inline code, and connections to this server only.
window.addEventListener("load", function () {
  window.ui = SwaggerUIBundle({
    url: "/v1/openapi.json",
    dom_id: "#swagger-ui",
    presets: [SwaggerUIBundle.presets.apis],
    // The base layout has no top bar, whose address box would load other descriptions.
    layout: "BaseLayout",
    deepLinking: true,
    // The validator badge would send the description to validator.swagger.io.
    validatorUrl: null,
    // Nothing from the address bar (?url=, ?configUrl=): this page shows this server's API only.
    queryConfigEnabled: false,
    // A key given to Authorize stays in this page; a reload forgets it.
    persistAuthorization: false,
    displayRequestDuration: true,
    filter: true,
  });
});
