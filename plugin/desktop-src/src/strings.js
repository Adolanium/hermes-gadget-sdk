// The page's copy that names the gateway. Classic Hermes Desktop calls the process that holds device
// connections the gateway; the redesigned shell says Hermes (its DESIGN.md: "Gateways" become
// "Machines", and service operations say "Restart Hermes"). The `redesign` layer holds only the
// strings whose words differ. Command names such as `hermes gateway setup` stay as they are.
export const STRINGS = {
  en: {
    setupOff: 'Gadgets connect to your Hermes gateway. The platform is off on this Hermes.',
    setupRestart: 'Restart the gateway (quit and reopen Hermes Desktop).',
    chipSilent: 'Gateway not reporting'
  }
}

export const REDESIGN_STRINGS = {
  en: {
    setupOff: 'Gadgets connect to Hermes. The Gadget platform is off on this Hermes.',
    setupRestart: 'Restart Hermes (quit and reopen Hermes Desktop).',
    chipSilent: 'Hermes not reporting'
  }
}

/** A translator for a Desktop whose SDK has no plugin strings: the classic English. */
export const classicT = key => STRINGS.en[key] ?? key
