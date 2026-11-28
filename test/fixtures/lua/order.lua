-- Ordinary business calculation used by the lifecycle and installed SDK tests.
function order_total(args)
    return {code = args.quantity * args.price, message = string.upper(args.label)}
end
