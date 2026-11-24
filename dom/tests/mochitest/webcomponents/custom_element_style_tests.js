// Shared by the mochitest and the native MorphOS chrome runner.
function runCustomElementStyleTests(win, check) {
  class StyleObserver extends win.HTMLElement {
    constructor() {
      super();
      this.changes = [];
      this.reflectStyle = false;
      this.reachedLimit = false;
    }
    static get observedAttributes() { return ["style"]; }
    attributeChangedCallback(name, oldValue, newValue) {
      this.changes.push([oldValue, newValue]);
      // Keep the old broken engine runnable as a negative control. Hitting the
      // bound fails the test rather than exhausting the script/native stack.
      if (this.changes.length >= 16) {
        this.reachedLimit = true;
        return;
      }
      if (this.reflectStyle && oldValue !== newValue) {
        this.style = newValue;
      }
    }
  }
  win.customElements.define("test-style-observer", StyleObserver);
  for (let connected of [false, true]) {
    let element = new StyleObserver();
    let where = connected ? "connected" : "detached";
    if (connected) win.document.body.appendChild(element);
    check(element.style.cssText === "" && !element.hasAttribute("style"),
          where + ": reading style does not create an attribute");
    element.style.setProperty("color", "not-a-color");
    check(!element.hasAttribute("style") && element.changes.length === 0,
          where + ": invalid property does not create an attribute or callback");

    element.changes = [];
    element.reflectStyle = true;
    element.style = "";
    element.style.cssText = "";
    element.style = "";
    check(!element.reachedLimit && element.changes.length < 8,
          where + ": empty style reflection terminates", element.changes);
    check(element.hasAttribute("style") && element.getAttribute("style") === "",
          where + ": empty style remains a present empty attribute");
    check(element.changes.filter(change => change[0] === null).length === 1 &&
          element.changes.every(change => change[1] === ""),
          where + ": only the first empty style mutation has a null old value",
          element.changes);
    element.reflectStyle = false;

    function transition(label, change, expected) {
      let oldValue = element.getAttribute("style");
      element.changes = [];
      change();
      let newValue = element.getAttribute("style");
      if (arguments.length === 3) {
        check(newValue === expected, where + ": " + label + " stores its value",
              {expected, actual:newValue});
      }
      check(element.changes.length === 1 &&
            element.changes[0][0] === oldValue && element.changes[0][1] === newValue,
            where + ": " + label + " reports one correct old/new pair",
            {expected:[oldValue, newValue], actual:element.changes});
    }
    transition("nonempty cssText", () => { element.style.cssText = "color: red"; },
               "color: red;");
    transition("property edit", () => { element.style.color = "blue"; },
               "color: blue;");
    transition("property removal", () => { element.style.removeProperty("color"); }, "");
    transition("attribute removal", () => { element.removeAttribute("style"); }, null);
    transition("first nonempty cssText", () => { element.style.cssText = "color: green"; },
               "color: green;");
    transition("clear cssText", () => { element.style.cssText = ""; }, "");
    transition("ordinary setAttribute", () => { element.setAttribute("style", "color: red"); },
               "color: red");

    transition("camelCase property", () => { element.style.backgroundColor = "red"; });
    check(element.style.getPropertyValue("background-color") === "red",
          where + ": camelCase property stores the requested value");
    transition("dashed property alias", () => { element.style["background-color"] = "blue"; });
    check(element.style.getPropertyValue("background-color") === "blue",
          where + ": dashed alias stores the requested value");
    transition("cssFloat property", () => { element.style.cssFloat = "left"; });
    check(element.style.getPropertyValue("float") === "left",
          where + ": cssFloat stores the requested value");

    // Start from a known authored value for the observer's oldValue assertion.
    element.setAttribute("style", "color: red");

    let observer = new win.MutationObserver(() => {});
    observer.observe(element, {attributes:true, attributeOldValue:true});
    transition("observed property edit", () => { element.style.color = "blue"; },
               "color: blue;");
    let records = observer.takeRecords();
    check(records.length === 1 && records[0].attributeName === "style" &&
          records[0].oldValue === "color: red",
          where + ": mutation observers retain the previous style value");
    observer.disconnect();
    if (connected) element.remove();
  }
}
