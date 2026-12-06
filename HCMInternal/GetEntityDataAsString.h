#pragma once
#include "pch.h"
#include "GameState.h"
#include "GetObjectAddress.h"
#include "GetObjectPhysics.h"
#include "GetObjectHealth.h"
#include "FormatOrWaiting.h"

template <GameState::Value gameT>
class GetEntityDataAsString // mostly designed for ai actors
{
public:
	// setup stringstream formatting flags and preallocate some memory
	std::ostringstream ss = (static_cast<std::ostringstream&&>(std::ostringstream{} << std::setprecision(6) << std::fixed << std::showpos << std::string(200, '\0')));
	std::string buildDataString()
	{
		ss.str("");

		ss << "Entity Data " << entityDatum << ":" << std::endl;

		lockOrThrow(getObjectAddressWeak, getObjectAddress);

		CommonObjectType thisEntityType = CommonObjectType::Biped;
		uintptr_t entityAddy = 0;
		bool entityReady = false;
		try
		{
			if (getObjectAddress->isValidDatum(entityDatum))
			{
				entityAddy = getObjectAddress->getObjectAddress(entityDatum, &thisEntityType);
				entityReady = true;
			}
		}
		catch (const HCMRuntimeException&)
		{
			entityReady = false;
		}

		const bool typeIsBipedOrUnknown = !entityReady || thisEntityType == CommonObjectType::Biped;
		const bool typeIsBipedVehicleOrUnknown = typeIsBipedOrUnknown || thisEntityType == CommonObjectType::Vehicle;

		if (showEntityType)
		{
			ss << " Entity Type: " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
				o << magic_enum::enum_name<CommonObjectType>(thisEntityType);
			}) << std::endl;
		}

		if (getObjectTagNameOptionalWeak.has_value())
		{
			LOG_ONCE(PLOG_DEBUG << "calling getObjectTagName");
			ss << " Name: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getObjectTagNameOptionalWeak.value(), getObjectTagName);
				o << getObjectTagName->getObjectTagName(entityDatum);
			}) << std::endl;
		}

		if (getObjectPhysicsOptionalWeakPos.has_value())
		{
			ss << " Pos: " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
				lockOrThrow(getObjectPhysicsOptionalWeakPos.value(), getObjectPhysics);
				o << vec3ToString(*getObjectPhysics->getObjectPosition(entityDatum));
			}) << std::endl;
		}

		if (typeIsBipedVehicleOrUnknown && getObjectPhysicsOptionalWeakVel.has_value())
		{
			ss << " Velocity: " << std::endl;
			if (velocityAbsolute)
			{
				ss << "  Abs: " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
					lockOrThrow(getObjectPhysicsOptionalWeakVel.value(), getObjectPhysics);
					o << *getObjectPhysics->getObjectVelocity(entityDatum);
				}) << std::endl;
			}

			if (velocityXY)
			{
				ss << "  XY:  " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
					lockOrThrow(getObjectPhysicsOptionalWeakVel.value(), getObjectPhysics);
					const auto* currentVelocity = getObjectPhysics->getObjectVelocity(entityDatum);
					o << std::sqrtf(std::pow(currentVelocity->x, 2) + std::pow(currentVelocity->y, 2));
				}) << std::endl;
			}

			if (velocityXYZ)
			{
				ss << "  XYZ: " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
					lockOrThrow(getObjectPhysicsOptionalWeakVel.value(), getObjectPhysics);
					const auto* currentVelocity = getObjectPhysics->getObjectVelocity(entityDatum);
					o << std::sqrtf(std::pow(currentVelocity->x, 2) + std::pow(currentVelocity->y, 2) + std::pow(currentVelocity->z, 2));
				}) << std::endl;
			}
		}

		if (typeIsBipedVehicleOrUnknown && getObjectHealthOptionalWeak.has_value())
		{
			ss << " Health: " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
				lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
				o << getObjectHealth->getObjectHealth(entityAddy, thisEntityType).value;
			}) << std::endl;

			constexpr float gameTickRate = gameT == GameState::Value::Halo1 ? 30.f : 60.f;

			if constexpr (gameT == GameState::Value::HaloReach || gameT == GameState::Value::Halo4)
			{
				if (typeIsBipedOrUnknown && showHealthShieldCooldown)
				{
					ss << "  Cooldown: " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
						lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
						const auto healthCooldown = getObjectHealth->getObjectHealthCooldown(entityAddy, thisEntityType);
						o << (healthCooldown == 0 ? 0.f : ((float)healthCooldown / gameTickRate)) << "s";
					}) << std::endl;
				}
			}

			if (typeIsBipedOrUnknown)
			{
				ss << " Shield: " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
					lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
					o << getObjectHealth->getObjectShields(entityAddy, thisEntityType).value;
				}) << std::endl;
			}

			if (typeIsBipedOrUnknown && showHealthShieldCooldown)
			{
				ss << "  Cooldown: " << formatOrWaiting(ss, entityReady, [&](std::ostream& o) {
					lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
					const auto shieldCooldown = getObjectHealth->getObjectShieldCooldown(entityAddy, thisEntityType);
					o << (shieldCooldown == 0 ? 0.f : ((float)shieldCooldown / gameTickRate)) << "s";
				}) << std::endl;
			}

			if (getBipedsVehicleDatumOptionalWeak.has_value() && typeIsBipedOrUnknown)
			{
				bool vehicleIsPresent = !entityReady;
				Datum vehicleDatum;
				if (entityReady)
				{
					try
					{
						lockOrThrow(getBipedsVehicleDatumOptionalWeak.value(), getBipedsVehicleDatum);
						vehicleDatum = getBipedsVehicleDatum->getBipedsVehicleDatum(entityAddy);
						vehicleIsPresent = !vehicleDatum.isNull() && getObjectAddress->isValidDatum(vehicleDatum);
					}
					catch (const HCMRuntimeException&)
					{
						vehicleIsPresent = true;
					}
				}

				if (vehicleIsPresent)
				{
					ss << " Vehi Health: " << formatOrWaiting(ss, entityReady && !vehicleDatum.isNull(), [&](std::ostream& o) {
						lockOrThrow(getObjectHealthOptionalWeak.value(), getObjectHealth);
						o << getObjectHealth->getObjectHealth(vehicleDatum).value;
					}) << std::endl;
				}
			}
		}

		return ss.str();
	}


	GetEntityDataAsString(std::weak_ptr<GetObjectAddress> getObjectAddress)
		: getObjectAddressWeak(getObjectAddress)
	{

	}


	// necessary injected services
	std::weak_ptr<GetObjectAddress> getObjectAddressWeak;

	// optional injected services
	std::optional<std::weak_ptr<GetObjectPhysics>> getObjectPhysicsOptionalWeakPos = std::nullopt; // getObjectPhysics duplicated for control purposes (pos vs vel)
	std::optional<std::weak_ptr<GetObjectPhysics>> getObjectPhysicsOptionalWeakVel = std::nullopt;
	std::optional<std::weak_ptr<GetObjectHealth>> getObjectHealthOptionalWeak = std::nullopt; // getObjectHealth duplicated for control purposes (main vs vehicle)
	std::optional<std::weak_ptr<GetObjectTagName>> getObjectTagNameOptionalWeak = std::nullopt;
	std::optional<std::weak_ptr<GetBipedsVehicleDatum>> getBipedsVehicleDatumOptionalWeak = std::nullopt;

	// control
	Datum entityDatum;
	bool showEntityType;
	bool velocityAbsolute;
	bool velocityXY;
	bool velocityXYZ;
	bool showHealthShieldCooldown;

};
