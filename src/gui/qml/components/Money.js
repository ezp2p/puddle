.pragma library
// A shop's amounts are in the currency's smallest unit, as Stripe takes them: a hundredth, except where the currency has none
// (Stripe's zero-decimal currencies; it takes ISK and UGX in hundredths, so they are not here).
const whole = ["bif", "clp", "djf", "gnf", "jpy", "kmf", "krw", "mga", "pyg", "rwf", "vnd", "vuv", "xaf", "xof", "xpf"]

function per(currency) { return whole.indexOf(String(currency || "").toLowerCase()) >= 0 ? 1 : 100 }
function amount(units, currency) { return (units / per(currency)).toFixed(per(currency) === 1 ? 0 : 2) }
function units(text, currency) { return Math.round(parseFloat(String(text).replace(",", ".")) * per(currency)) }
